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

// Datenquellen-Callback: liefert bei jedem Lesen oder Abtasten den aktuellen Stand
UA_StatusCode readValue(UA_Server* /*server*/, const UA_NodeId* /*sessionId*/,
                        void* /*sessionContext*/, const UA_NodeId* /*nodeId*/, void* nodeContext,
                        UA_Boolean includeSourceTimeStamp, const UA_NumericRange* range,
                        UA_DataValue* dataValue) {
    if (range != nullptr) {
        dataValue->hasStatus = true;
        dataValue->status = UA_STATUSCODE_BADINDEXRANGEINVALID;
        return UA_STATUSCODE_GOOD;
    }

    const auto* ctx = static_cast<const OpcUaServer::NodeContext*>(nodeContext);

    // Beim Anlegen prüft open62541 den Wert; dann gibt es noch keinen, die Variable bleibt leer
    if (!ctx->serving->load()) {
        return UA_STATUSCODE_GOOD;
    }
    const Sample sample = ctx->store->get();

    if (ctx->channel == nullptr) {
        UA_String text = UA_STRING(const_cast<char*>(connectionStateText(sample.quality)));
        UA_Variant_setScalarCopy(&dataValue->value, &text, &UA_TYPES[UA_TYPES_STRING]);
        dataValue->hasValue = true;
        return UA_STATUSCODE_GOOD;
    }

    const auto value = decode(*ctx->channel, sample.regs);
    const bool hasValue = value.has_value() && sample.quality != SampleQuality::WaitingForData;

    const UA_StatusCode status = statusFor(sample, hasValue);
    if (hasValue && !UA_StatusCode_isBad(status)) {
        UA_Double v = *value;
        UA_Variant_setScalarCopy(&dataValue->value, &v, &UA_TYPES[UA_TYPES_DOUBLE]);
        dataValue->hasValue = true;
    }
    dataValue->hasStatus = status != UA_STATUSCODE_GOOD;
    dataValue->status = status;

    // Quell-Zeitstempel = Zeitpunkt der letzten beantworteten Modbus-Abfrage (L-F2)
    if (includeSourceTimeStamp && sample.sourceTime != 0) {
        dataValue->hasSourceTimestamp = true;
        dataValue->sourceTimestamp = sample.sourceTime;
    }
    return UA_STATUSCODE_GOOD;
}

// Schreiben ist nicht vorgesehen (Q-S1). Nur beim Anlegen setzt open62541 einen
// Startwert; den nimmt der Callback an und verwirft ihn.
UA_StatusCode writeValue(UA_Server* /*server*/, const UA_NodeId* /*sessionId*/,
                         void* /*sessionContext*/, const UA_NodeId* /*nodeId*/, void* nodeContext,
                         const UA_NumericRange* /*range*/, const UA_DataValue* /*value*/) {
    const auto* ctx = static_cast<const OpcUaServer::NodeContext*>(nodeContext);
    return ctx->serving->load() ? UA_STATUSCODE_BADNOTWRITABLE : UA_STATUSCODE_GOOD;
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

OpcUaServer::OpcUaServer(std::vector<ServedSlave> slaves, std::uint16_t port)
    : slaves_(std::move(slaves)) {
    // Ohne Verschlüsselung, anonymer Zugang
    UA_ServerConfig config{};
    if (UA_ServerConfig_setMinimal(&config, port, nullptr) != UA_STATUSCODE_GOOD) {
        UA_ServerConfig_clean(&config);
        throw std::runtime_error("UA_ServerConfig_setMinimal failed");
    }
    config.accessControl.allowAddNode = denyAddNode;
    config.accessControl.allowAddReference = denyAddReference;
    config.accessControl.allowDeleteNode = denyDeleteNode;
    config.accessControl.allowDeleteReference = denyDeleteReference;
    server_ = UA_Server_newWithConfig(&config);
    if (server_ == nullptr) {
        throw std::runtime_error("UA_Server_newWithConfig failed");
    }
    namespaceIndex_ = UA_Server_addNamespace(server_, kNamespaceUri);
    try {
        for (const auto& slave : slaves_) {
            addSlaveNodes(slave);
        }
    } catch (...) {
        // Der Destruktor läuft bei einer Ausnahme im Konstruktor nicht
        UA_Server_delete(server_);
        throw;
    }
    serving_ = true;
}

OpcUaServer::~OpcUaServer() { UA_Server_delete(server_); }

UA_StatusCode OpcUaServer::run(volatile UA_Boolean& running) {
    return UA_Server_run(server_, &running);
}

void OpcUaServer::addSlaveNodes(const ServedSlave& slave) {
    const SlaveConfig& config = slave.config;

    // Objekt für den Slave unter Objects
    UA_ObjectAttributes objAttr = UA_ObjectAttributes_default;
    const std::string& slaveName = config.name;
    objAttr.displayName = UA_LOCALIZEDTEXT(const_cast<char*>("en-US"), const_cast<char*>(slaveName.c_str()));
    objAttr.description = UA_LOCALIZEDTEXT(const_cast<char*>("en-US"),
                                           const_cast<char*>("Brownfield machine (Modbus TCP slave)"));
    const UA_NodeId slaveId = UA_NODEID_STRING(namespaceIndex_, const_cast<char*>(slaveName.c_str()));
    check(UA_Server_addObjectNode(server_, slaveId, UA_NODEID_NUMERIC(0, UA_NS0ID_OBJECTSFOLDER), UA_NODEID_NUMERIC(0, UA_NS0ID_ORGANIZES),
                            UA_QUALIFIEDNAME(namespaceIndex_, const_cast<char*>(slaveName.c_str())),
                            UA_NODEID_NUMERIC(0, UA_NS0ID_BASEOBJECTTYPE), objAttr, nullptr, nullptr),
          slaveName);

    const UA_DataSource source{readValue, writeValue};

    for (const Channel& channel : config.channels) {
        NodeContext& context = contexts_.emplace_back(slave.store, &channel, &serving_);
        const std::string& name = channel.name;
        const std::string nodeName = slaveName + "." + name;
        // Einheit steht in der Beschreibung der Variable
        const std::string description = channel.unit.empty() ? name : name + " in " + channel.unit;

        UA_VariableAttributes attr = UA_VariableAttributes_default;
        attr.displayName = UA_LOCALIZEDTEXT(const_cast<char*>("en-US"), const_cast<char*>(name.c_str()));
        attr.description =
            UA_LOCALIZEDTEXT(const_cast<char*>("en-US"), const_cast<char*>(description.c_str()));
        attr.dataType = UA_TYPES[UA_TYPES_DOUBLE].typeId;
        attr.valueRank = UA_VALUERANK_SCALAR;
        // Nur lesend (Q-S1)
        attr.accessLevel = UA_ACCESSLEVELMASK_READ;
        attr.userAccessLevel = UA_ACCESSLEVELMASK_READ;

        check(UA_Server_addDataSourceVariableNode(
            server_, UA_NODEID_STRING(namespaceIndex_, const_cast<char*>(nodeName.c_str())), slaveId,
            UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT), UA_QUALIFIEDNAME(namespaceIndex_, const_cast<char*>(name.c_str())),
            UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE), attr, source, &context, nullptr),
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
    const std::string stateNodeName = slaveName + ".ConnectionState";
    NodeContext& stateContext = contexts_.emplace_back(slave.store, nullptr, &serving_);
    check(UA_Server_addDataSourceVariableNode(
        server_, UA_NODEID_STRING(namespaceIndex_, const_cast<char*>(stateNodeName.c_str())),
        slaveId, UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT),
        UA_QUALIFIEDNAME(namespaceIndex_, const_cast<char*>("ConnectionState")),
        UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE), stateAttr, source, &stateContext, nullptr),
          stateNodeName);
}

}  // namespace gateway
