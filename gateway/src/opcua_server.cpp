#include "opcua_server.hpp"

#include <open62541/plugin/accesscontrol_default.h>
#include <open62541/plugin/pki_default.h>
#include <open62541/server_config_default.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace gateway {

namespace {

constexpr const char* kNamespaceUri = "urn:ba-retrofit-gateway";
// Muss mit der URI im Serverzertifikat übereinstimmen (tools/make_server_cert.sh)
constexpr const char* kApplicationUri = "urn:ba-retrofit-gateway:server";

// Sicherheitsrichtlinien, jeweils nur mit SignAndEncrypt (festgelegt am 29. November 2026)
const UA_String kPolicyAes256Sha256RsaPss =
    UA_STRING_STATIC("http://opcfoundation.org/UA/SecurityPolicy#Aes256_Sha256_RsaPss");
const UA_String kPolicyAes128Sha256RsaOaep =
    UA_STRING_STATIC("http://opcfoundation.org/UA/SecurityPolicy#Aes128_Sha256_RsaOaep");
const UA_String kPolicyBasic256Sha256 =
    UA_STRING_STATIC("http://opcfoundation.org/UA/SecurityPolicy#Basic256Sha256");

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

// Angemeldete Benutzer haben nur Leserecht: keine Attribute schreiben, keine Werte schreiben,
// keine Methoden aufrufen (Q-S1, L-S2). Das Gateway selbst schreibt über die Admin-Sitzung,
// für die open62541 diese Prüfungen nicht anwendet.
UA_UInt32 readOnlyRightsMask(UA_Server* /*server*/, UA_AccessControl* /*ac*/,
                             const UA_NodeId* /*sessionId*/, void* /*sessionContext*/,
                             const UA_NodeId* /*nodeId*/, void* /*nodeContext*/) {
    return 0;
}

UA_Byte readOnlyAccessLevel(UA_Server* /*server*/, UA_AccessControl* /*ac*/,
                            const UA_NodeId* /*sessionId*/, void* /*sessionContext*/,
                            const UA_NodeId* /*nodeId*/, void* /*nodeContext*/) {
    return UA_ACCESSLEVELMASK_READ;
}

UA_Boolean denyExecute(UA_Server* /*server*/, UA_AccessControl* /*ac*/,
                       const UA_NodeId* /*sessionId*/, void* /*sessionContext*/,
                       const UA_NodeId* /*methodId*/, void* /*methodContext*/) {
    return false;
}

UA_Boolean denyExecuteOnObject(UA_Server* /*server*/, UA_AccessControl* /*ac*/,
                               const UA_NodeId* /*sessionId*/, void* /*sessionContext*/,
                               const UA_NodeId* /*methodId*/, void* /*methodContext*/,
                               const UA_NodeId* /*objectId*/, void* /*objectContext*/) {
    return false;
}

// Anmeldung der Standard-Zugriffskontrolle; ein Gateway-Prozess hat genau einen Server
decltype(UA_AccessControl::activateSession) g_defaultActivateSession = nullptr;

// Anmeldung nur mit Benutzername und Passwort. Die Standard-Zugriffskontrolle nimmt sonst auch
// ein Benutzerzertifikat an, sobald eine Zertifikatsprüfung eingerichtet ist.
UA_StatusCode activatePasswordSession(UA_Server* server, UA_AccessControl* ac,
                                      const UA_EndpointDescription* endpoint,
                                      const UA_ByteString* remoteCertificate,
                                      const UA_NodeId* sessionId,
                                      const UA_ExtensionObject* token, void** sessionContext) {
    if (token == nullptr || token->encoding < UA_EXTENSIONOBJECT_DECODED ||
        token->content.decoded.type != &UA_TYPES[UA_TYPES_USERNAMEIDENTITYTOKEN]) {
        return UA_STATUSCODE_BADIDENTITYTOKENINVALID;
    }
    return g_defaultActivateSession(server, ac, endpoint, remoteCertificate, sessionId, token,
                                    sessionContext);
}

std::vector<UA_Byte> readBinaryFile(const std::filesystem::path& path, std::string_view what) {
    std::ifstream file{path, std::ios::binary};
    if (!file) {
        throw std::runtime_error(std::format("{}: cannot read {}", path.string(), what));
    }
    std::vector<UA_Byte> data{std::istreambuf_iterator<char>{file}, {}};
    if (data.empty()) {
        throw std::runtime_error(std::format("{}: {} is empty", path.string(), what));
    }
    return data;
}

// Zeigt auf die Daten, ohne sie zu kopieren; open62541 kopiert beim Einrichten selbst
UA_ByteString byteStringOf(std::vector<UA_Byte>& data) {
    return UA_ByteString{data.size(), data.data()};
}

void require(UA_StatusCode status, std::string_view what) {
    if (status != UA_STATUSCODE_GOOD) {
        throw std::runtime_error(std::format("{} failed: {}", what, UA_StatusCode_name(status)));
    }
}

// Zertifikatsprüfung über den Ordner der zugelassenen Clients. open62541 liest den Ordner bei
// jeder Prüfung neu ein, ein neues Client-Zertifikat gilt also ohne Neustart.
void useTrustedClients(UA_CertificateVerification& verification,
                       const std::filesystem::path& folder) {
    const std::string path = folder.string();
#ifdef UA_ENABLE_CERT_REJECTED_DIR
    const UA_StatusCode status =
        UA_CertificateVerification_CertFolders(&verification, path.c_str(), "", "", "");
#else
    const UA_StatusCode status =
        UA_CertificateVerification_CertFolders(&verification, path.c_str(), "", "");
#endif
    if (status != UA_STATUSCODE_GOOD) {
        throw std::runtime_error(std::format(
            "{}: cannot load the trusted client certificates (every file there must be a "
            "certificate): {}",
            path, UA_StatusCode_name(status)));
    }
}

// Sicherheitsrichtlinien, Zertifikatsprüfung, Benutzer und Endpunkte (Q-S3, L-S3, L-S4)
void configureSecurity(UA_ServerConfig& config, const SecurityConfig& security) {
    if (!std::filesystem::is_directory(security.trustedClients)) {
        throw std::runtime_error(
            std::format("{}: folder for trusted client certificates not found",
                        security.trustedClients.string()));
    }
    requireOwnerOnly(security.privateKey, "private key");
    std::vector<UA_Byte> certificateData = readBinaryFile(security.certificate, "certificate");
    std::vector<UA_Byte> keyData = readBinaryFile(security.privateKey, "private key");
    const UA_ByteString certificate = byteStringOf(certificateData);
    const UA_ByteString key = byteStringOf(keyData);
    const std::vector<UserLogin> users = loadUsers(security.users);

    UA_String_clear(&config.applicationDescription.applicationUri);
    config.applicationDescription.applicationUri = UA_String_fromChars(kApplicationUri);

    config.secureChannelPKI.logging = config.logging;
    config.sessionPKI.logging = config.logging;
    useTrustedClients(config.secureChannelPKI, security.trustedClients);
    useTrustedClients(config.sessionPKI, security.trustedClients);

    // None bleibt als Richtlinie vorhanden, weil Clients darüber die Endpunkte abfragen
    require(UA_ServerConfig_addSecurityPolicyNone(&config, &certificate), "SecurityPolicy None");
    require(UA_ServerConfig_addSecurityPolicyAes256Sha256RsaPss(&config, &certificate, &key),
            "SecurityPolicy Aes256_Sha256_RsaPss");
    require(UA_ServerConfig_addSecurityPolicyAes128Sha256RsaOaep(&config, &certificate, &key),
            "SecurityPolicy Aes128_Sha256_RsaOaep");
    require(UA_ServerConfig_addSecurityPolicyBasic256Sha256(&config, &certificate, &key),
            "SecurityPolicy Basic256Sha256");

    // Kein anonymer Zugang. Das Passwort wird auch über einen unverschlüsselten Kanal nur
    // verschlüsselt übertragen; open62541 nimmt dafür Basic256Sha256.
    std::vector<UA_UsernamePasswordLogin> logins;
    for (const auto& user : users) {
        logins.push_back({UA_STRING(const_cast<char*>(user.name.c_str())),
                          UA_STRING(const_cast<char*>(user.password.c_str()))});
    }
    require(UA_AccessControl_default(&config, false, &kPolicyBasic256Sha256, logins.size(),
                                     logins.data()),
            "access control");

    // Nur Benutzername und Passwort anbieten, keine Anmeldung mit Benutzerzertifikat
    UA_AccessControl& ac = config.accessControl;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < ac.userTokenPoliciesSize; ++i) {
        if (ac.userTokenPolicies[i].tokenType == UA_USERTOKENTYPE_USERNAME) {
            std::swap(ac.userTokenPolicies[kept], ac.userTokenPolicies[i]);
            ++kept;
        }
    }
    require(UA_Array_resize(reinterpret_cast<void**>(&ac.userTokenPolicies),
                            &ac.userTokenPoliciesSize, kept,
                            &UA_TYPES[UA_TYPES_USERTOKENPOLICY]),
            "removing user token policies");

    g_defaultActivateSession = ac.activateSession;
    ac.activateSession = activatePasswordSession;
    ac.getUserRightsMask = readOnlyRightsMask;
    ac.getUserAccessLevel = readOnlyAccessLevel;
    ac.getUserExecutable = denyExecute;
    ac.getUserExecutableOnObject = denyExecuteOnObject;
    ac.allowAddNode = denyAddNode;
    ac.allowAddReference = denyAddReference;
    ac.allowDeleteNode = denyDeleteNode;
    ac.allowDeleteReference = denyDeleteReference;

    for (const UA_String* policy :
         {&kPolicyAes256Sha256RsaPss, &kPolicyAes128Sha256RsaOaep, &kPolicyBasic256Sha256}) {
        require(UA_ServerConfig_addEndpoint(&config, *policy,
                                            UA_MESSAGESECURITYMODE_SIGNANDENCRYPT),
                "adding endpoint");
    }
    if (security.allowUnencrypted) {
        require(UA_ServerConfig_addEndpoint(&config, UA_SECURITY_POLICY_NONE_URI,
                                            UA_MESSAGESECURITYMODE_NONE),
                "adding endpoint without security");
    } else {
        // Über None nur die Endpunkte abfragen, keine Sitzung
        config.securityPolicyNoneDiscoveryOnly = true;
    }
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

    UA_ServerConfig config{};
    try {
        require(UA_ServerConfig_setBasics_withPort(&config, opcua.port), "server configuration");
        configureSecurity(config, opcua.security);
    } catch (...) {
        UA_ServerConfig_clean(&config);
        throw;
    }

    // Untergrenze für Sende- und Abtastintervall der Abonnements; das Sendeintervall begrenzt
    // die Latenz nach unten, weil Meldungen nur in diesem Takt verschickt werden (L-P1)
    config.publishingIntervalLimits.min = opcua.minPublishingIntervalMs;
    config.samplingIntervalLimits.min = opcua.minPublishingIntervalMs;
    // Obergrenze der Warteschlange je überwachter Variable; der Client fordert seine Größe an
    // und bekommt höchstens diesen Wert (L-Z5)
    config.queueSizeLimits.max = opcua.maxQueueSize;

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
