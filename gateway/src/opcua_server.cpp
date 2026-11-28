#include "opcua_server.hpp"

#include <open62541/server_config_default.h>

#include <stdexcept>
#include <string>
#include <utility>

namespace gateway {

namespace {

constexpr const char* kNamespaceUri = "urn:ba-retrofit-gateway";

// Statuscode je Messgröße: zuerst der Zustand der Verbindung, dann der Wert selbst
UA_StatusCode statusFor(const Sample& sample, bool hasValue) {
    switch (sample.quality) {
        case SampleQuality::WaitingForData:
            return UA_STATUSCODE_BADWAITINGFORINITIALDATA;
        case SampleQuality::NoCommunication:
            return UA_STATUSCODE_BADNOCOMMUNICATION;
        case SampleQuality::DeviceError:
            return UA_STATUSCODE_BADDEVICEFAILURE;
        case SampleQuality::LastUsable:
            return hasValue ? UA_STATUSCODE_UNCERTAINLASTUSABLEVALUE : UA_STATUSCODE_BADSENSORFAILURE;
        case SampleQuality::Good:
            // 0x8000 im Register: Sensor liefert keinen Wert (Q-F2)
            return hasValue ? UA_STATUSCODE_GOOD : UA_STATUSCODE_BADSENSORFAILURE;
    }
    return UA_STATUSCODE_BADINTERNALERROR;
}

// Bricht ab, wenn ein Knoten nicht angelegt werden konnte
void check(UA_StatusCode status, const std::string& node) {
    if (status != UA_STATUSCODE_GOOD) {
        throw std::runtime_error("adding node " + node + " failed: " + UA_StatusCode_name(status));
    }
}

const char* connectionStateText(SampleQuality quality) {
    switch (quality) {
        case SampleQuality::WaitingForData:
            return "waiting";
        case SampleQuality::NoCommunication:
            return "offline";
        case SampleQuality::DeviceError:
            return "device error";
        case SampleQuality::Good:
        case SampleQuality::LastUsable:
            return "online";
    }
    return "unknown";
}

UA_LocalizedText text(const std::string& s) {
    return UA_LOCALIZEDTEXT(const_cast<char*>("en-US"), const_cast<char*>(s.c_str()));
}

// Clients dürfen den Adressraum nicht verändern: Knoten und Referenzen anlegen oder
// löschen bleibt dem Gateway selbst vorbehalten (Q-S1). Ohne diese Sperre erlaubt die
// Standard-Zugriffskontrolle von open62541 auch anonymen Clients AddNodes und DeleteNodes.
UA_Boolean denyAddNode(UA_Server* /*server*/, UA_AccessControl* /*ac*/,
                       const UA_NodeId* /*sessionId*/, void* /*sessionContext*/,
                       const UA_AddNodesItem* /*item*/) {
    return false;
}

UA_Boolean denyAddReference(UA_Server* /*server*/, UA_AccessControl* /*ac*/,
                            const UA_NodeId* /*sessionId*/, void* /*sessionContext*/,
                            const UA_AddReferencesItem* /*item*/) {
    return false;
}

UA_Boolean denyDeleteNode(UA_Server* /*server*/, UA_AccessControl* /*ac*/,
                          const UA_NodeId* /*sessionId*/, void* /*sessionContext*/,
                          const UA_DeleteNodesItem* /*item*/) {
    return false;
}

UA_Boolean denyDeleteReference(UA_Server* /*server*/, UA_AccessControl* /*ac*/,
                               const UA_NodeId* /*sessionId*/, void* /*sessionContext*/,
                               const UA_DeleteReferencesItem* /*item*/) {
    return false;
}

}  // namespace

OpcUaServer::OpcUaServer(std::vector<SlaveConfig> slaves, const OpcUaConfig& opcua) {
    for (auto& slave : slaves) {
        SlaveNodes nodes{std::move(slave), {}, {}};
        for (const auto& channel : nodes.config.channels) {
            nodes.channelNodeIds.push_back(nodes.config.name + "." + channel.name);
        }
        nodes.stateNodeId = nodes.config.name + ".ConnectionState";
        slaves_.push_back(std::move(nodes));
    }

    // Ohne Verschlüsselung, anonymer Zugang
    UA_ServerConfig config{};
    if (UA_ServerConfig_setMinimal(&config, opcua.port, nullptr) != UA_STATUSCODE_GOOD) {
        UA_ServerConfig_clean(&config);
        throw std::runtime_error("UA_ServerConfig_setMinimal failed");
    }
    config.accessControl.allowAddNode = denyAddNode;
    config.accessControl.allowAddReference = denyAddReference;
    config.accessControl.allowDeleteNode = denyDeleteNode;
    config.accessControl.allowDeleteReference = denyDeleteReference;

    // Untergrenze für Sende- und Abtastintervall der Abonnements; das Sendeintervall begrenzt
    // die Latenz nach unten, weil Meldungen nur in diesem Takt verschickt werden (L-P1)
    config.publishingIntervalLimits.min = opcua.minPublishingIntervalMs;
    config.samplingIntervalLimits.min = opcua.minPublishingIntervalMs;

    server_ = UA_Server_newWithConfig(&config);
    if (server_ == nullptr) {
        throw std::runtime_error("UA_Server_newWithConfig failed");
    }
    namespaceIndex_ = UA_Server_addNamespace(server_, kNamespaceUri);
    try {
        for (std::size_t i = 0; i < slaves_.size(); ++i) {
            addSlaveNodes(slaves_[i]);
            // Startzustand: noch kein Wert gelesen
            const UA_StatusCode status = update(i, Sample{});
            if (status != UA_STATUSCODE_GOOD) {
                throw std::runtime_error("initialising " + slaves_[i].config.name +
                                         " failed: " + UA_StatusCode_name(status));
            }
        }
    } catch (...) {
        // Der Destruktor läuft bei einer Ausnahme im Konstruktor nicht
        UA_Server_delete(server_);
        throw;
    }
}

OpcUaServer::~OpcUaServer() { UA_Server_delete(server_); }

UA_StatusCode OpcUaServer::run(volatile UA_Boolean& running) {
    return UA_Server_run(server_, &running);
}

UA_StatusCode OpcUaServer::update(std::size_t index, const Sample& sample) {
    const SlaveNodes& slave = slaves_.at(index);
    const UA_DateTime now = UA_DateTime_now();
    UA_StatusCode result = UA_STATUSCODE_GOOD;

    for (std::size_t i = 0; i < slave.config.channels.size(); ++i) {
        const auto value = decode(slave.config.channels[i], sample.regs);
        const bool hasValue = value.has_value() && sample.quality != SampleQuality::WaitingForData;
        const UA_StatusCode status = statusFor(sample, hasValue);

        UA_DataValue dataValue;
        UA_DataValue_init(&dataValue);
        UA_Double v = hasValue ? *value : 0.0;
        if (hasValue && !UA_StatusCode_isBad(status)) {
            // Zeigt auf v; UA_Server_writeDataValue kopiert den Wert
            UA_Variant_setScalar(&dataValue.value, &v, &UA_TYPES[UA_TYPES_DOUBLE]);
            dataValue.hasValue = true;
        }
        dataValue.hasStatus = true;
        dataValue.status = status;
        // Quell-Zeitstempel = Zeitpunkt der letzten beantworteten Modbus-Abfrage (L-F2)
        if (sample.sourceTime != 0) {
            dataValue.hasSourceTimestamp = true;
            dataValue.sourceTimestamp = sample.sourceTime;
        }
        dataValue.hasServerTimestamp = true;
        dataValue.serverTimestamp = now;

        const UA_NodeId nodeId = UA_NODEID_STRING(
            namespaceIndex_, const_cast<char*>(slave.channelNodeIds[i].c_str()));
        const UA_StatusCode written = UA_Server_writeDataValue(server_, nodeId, dataValue);
        if (result == UA_STATUSCODE_GOOD) {
            result = written;
        }
    }

    // Zustand der Verbindung zum Slave (L-Z1)
    UA_String state = UA_STRING(const_cast<char*>(connectionStateText(sample.quality)));
    UA_Variant stateValue;
    UA_Variant_setScalar(&stateValue, &state, &UA_TYPES[UA_TYPES_STRING]);
    const UA_NodeId stateId =
        UA_NODEID_STRING(namespaceIndex_, const_cast<char*>(slave.stateNodeId.c_str()));
    const UA_StatusCode written = UA_Server_writeValue(server_, stateId, stateValue);
    return result == UA_STATUSCODE_GOOD ? written : result;
}

void OpcUaServer::addSlaveNodes(const SlaveNodes& slave) {
    const std::string& slaveName = slave.config.name;

    // Objekt für den Slave unter Objects
    UA_ObjectAttributes objAttr = UA_ObjectAttributes_default;
    objAttr.displayName = text(slaveName);
    objAttr.description = UA_LOCALIZEDTEXT(const_cast<char*>("en-US"),
                                           const_cast<char*>("Brownfield machine (Modbus TCP slave)"));
    const UA_NodeId slaveId = UA_NODEID_STRING(namespaceIndex_, const_cast<char*>(slaveName.c_str()));
    check(UA_Server_addObjectNode(server_, slaveId, UA_NODEID_NUMERIC(0, UA_NS0ID_OBJECTSFOLDER),
                                  UA_NODEID_NUMERIC(0, UA_NS0ID_ORGANIZES),
                                  UA_QUALIFIEDNAME(namespaceIndex_, const_cast<char*>(slaveName.c_str())),
                                  UA_NODEID_NUMERIC(0, UA_NS0ID_BASEOBJECTTYPE), objAttr, nullptr,
                                  nullptr),
          slaveName);

    for (std::size_t i = 0; i < slave.config.channels.size(); ++i) {
        const Channel& channel = slave.config.channels[i];
        const std::string& nodeName = slave.channelNodeIds[i];
        // Einheit steht in der Beschreibung der Variable
        const std::string description =
            channel.unit.empty() ? channel.name : channel.name + " in " + channel.unit;

        UA_VariableAttributes attr = UA_VariableAttributes_default;
        attr.displayName = text(channel.name);
        attr.description = text(description);
        attr.dataType = UA_TYPES[UA_TYPES_DOUBLE].typeId;
        attr.valueRank = UA_VALUERANK_SCALAR;
        // Für Clients nur lesend (Q-S1); das Gateway schreibt über die Admin-Sitzung
        attr.accessLevel = UA_ACCESSLEVELMASK_READ;
        attr.userAccessLevel = UA_ACCESSLEVELMASK_READ;

        check(UA_Server_addVariableNode(
                  server_, UA_NODEID_STRING(namespaceIndex_, const_cast<char*>(nodeName.c_str())),
                  slaveId, UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT),
                  UA_QUALIFIEDNAME(namespaceIndex_, const_cast<char*>(channel.name.c_str())),
                  UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE), attr, nullptr, nullptr),
              nodeName);
    }

    // Zustand der Verbindung zum Slave (L-Z1)
    UA_VariableAttributes stateAttr = UA_VariableAttributes_default;
    stateAttr.displayName = UA_LOCALIZEDTEXT(const_cast<char*>("en-US"), const_cast<char*>("ConnectionState"));
    stateAttr.description = UA_LOCALIZEDTEXT(const_cast<char*>("en-US"),
                                             const_cast<char*>("waiting, online, offline or device error"));
    stateAttr.dataType = UA_TYPES[UA_TYPES_STRING].typeId;
    stateAttr.valueRank = UA_VALUERANK_SCALAR;
    stateAttr.accessLevel = UA_ACCESSLEVELMASK_READ;
    stateAttr.userAccessLevel = UA_ACCESSLEVELMASK_READ;
    check(UA_Server_addVariableNode(
              server_, UA_NODEID_STRING(namespaceIndex_, const_cast<char*>(slave.stateNodeId.c_str())),
              slaveId, UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT),
              UA_QUALIFIEDNAME(namespaceIndex_, const_cast<char*>("ConnectionState")),
              UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE), stateAttr, nullptr, nullptr),
          slave.stateNodeId);
}

}  // namespace gateway
