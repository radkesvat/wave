#include "node_library.h"

#include "waterwall_schematic.h"

#include <algorithm>
#include <set>
#include <string_view>
#include <utility>

namespace wave {
namespace {

NodeLibraryFamily pair(const std::string& stem, const std::string& label, const std::string& description,
                       const char* first = "Client", const char* second = "Server")
{
    return {label, description, {{first, stem + first}, {second, stem + second}}};
}

NodeLibraryFamily single(const std::string& type, const std::string& label, const std::string& description)
{
    return {label, description, {{type, type}}};
}

std::vector<NodeLibraryCategory> known_families()
{
    return {
        {"Connections",
         {
             pair("Tcp", "TCP", "Accept or open a TCP connection.", "Listener", "Connector"),
             pair("Udp", "UDP", "Receive or send UDP datagrams.", "Listener", "Connector"),
             pair("TcpUdp", "TCP / UDP", "Handle both protocols at one endpoint.", "Listener", "Connector"),
             single("TunDevice", "TUN device", "Read and write IP packets on a virtual interface."),
             single("RawSocket", "Raw socket", "Read and write IP packets through a raw socket."),
             single("UdpStatelessSocket", "Stateless UDP socket", "Share a bound UDP socket across peers."),
         }},
        {"Proxies",
         {
             pair("Socks5", "SOCKS5", "Forward proxy requests using SOCKS5."),
             pair("HttpProxy", "HTTP proxy", "Forward HTTP requests and CONNECT tunnels."),
             pair("Vless", "VLESS", "Carry proxy requests with a VLESS user ID."),
             pair("Vmess", "VMess", "Carry proxy requests with VMess authentication."),
             pair("Trojan", "Trojan", "Carry password-authenticated proxy requests."),
         }},
        {"Transports",
         {
             pair("Http", "HTTP tunnel", "Carry a stream over HTTP or WebSocket."),
             pair("Quic", "QUIC", "Carry a reliable stream over QUIC."),
             pair("Kcp", "KCP", "Build a reliable stream over a datagram path."),
             pair("Enet", "ENet", "Carry a reliable stream over ENet."),
             pair("Gns", "GNS", "Carry a stream with GameNetworkingSockets."),
             pair("Rtmp", "RTMP", "Carry a stream in RTMP frames."),
             pair("Bgp4", "BGP4", "Wrap traffic in BGP-style frames."),
             pair("UdpOverTcp", "UDP over TCP", "Carry individual datagrams over a stream."),
             pair("Mux", "Multiplexing", "Share a transport across several connections."),
             pair("Reverse", "Reverse tunnel", "Reach a peer through a connection it initiates."),
             pair("ConnectionFisher", "Connection fisher", "Race connections to find a working path."),
             pair("ConnectionStripe", "Connection striping", "Spread one stream across several connections."),
             pair("HalfDuplex", "Half duplex", "Use separate connections for upload and download."),
             pair("KeepAlive", "Keepalive", "Use heartbeats to detect broken connections."),
             pair("Header", "Header", "Carry port or PROXY protocol metadata."),
         }},
        {"Security",
         {
             pair("Tls", "TLS", "Encrypt a stream using TLS."),
             pair("Reality", "Reality", "Authenticate tunnel traffic alongside ordinary TLS visits."),
             pair("WireGuard", "WireGuard", "Authenticate peers and encrypt IP packets."),
             pair("Authentication", "Authentication", "Synchronize users between a client and its server."),
             pair("Encryption", "Encryption", "Apply authenticated encryption to traffic."),
             pair("Obfuscator", "Obfuscator", "Scramble payload bytes using XOR."),
         }},
        {"Packet tools",
         {
             {"Packet / stream",
              "Carry IP packets over a byte stream.",
              {{"To stream", "PacketsToStream"}, {"To packets", "StreamToPackets"}}},
             {"Connection / packet",
              "Convert between connections and raw IPv4 packets.",
              {{"To packets", "ConnectionToPackets"}, {"To connection", "PacketsToConnection"}}},
             single("PacketSplitStream", "Packet split stream",
                    "Split a packet path into upload and return branches."),
             pair("Ping", "Ping", "Carry traffic in IPv4 ICMP packets."),
             pair("Ping6", "Ping6", "Carry IPv4 packets using ICMPv6-style framing."),
             pair("FakeTcpHeader", "Fake TCP header", "Add and remove TCP headers on IP packets."),
             single("IpManipulator", "IP manipulator", "Modify packets using configured rules."),
             single("IpOverrider", "IP overrider", "Rewrite packet addresses and ports."),
             single("SynReply", "SYN reply", "Answer matching TCP SYN packets with a SYN-ACK."),
         }},
        {"Routing & control",
         {
             single("Router", "Router", "Choose a branch using routing rules."),
             single("SniffRouter", "Sniff router", "Choose a branch by inspecting traffic."),
             single("Bridge", "Bridge", "Join two branches within one configuration."),
             single("DomainResolver", "Domain resolver", "Resolve destination names before forwarding."),
             single("APIServer", "API server", "Serve permitted node management operations."),
             single("UserController", "User controller", "Enforce limits for authenticated users."),
             single("SpeedLimit", "Speed limit", "Limit the throughput of a connection."),
             single("SoftIpLimiter", "Soft IP limiter", "Limit source IPs per VLESS or Trojan user."),
             single("StreamFragmenter", "Stream fragmenter",
                    "Split selected TCP payloads into smaller pieces."),
         }},
        {"Diagnostics",
         {
             pair("SpeedTest", "Speed test", "Measure throughput on a configured path."),
             pair("Tester", "Tester", "Generate and verify test traffic."),
             {"Packet discovery",
              "Generate or count IPv4 test packets.",
              {{"Generator", "PacketGenerator"}, {"Counter", "PacketCounter"}}},
             single("LoggerTunnel", "Logger", "Log traffic as it passes through a chain."),
             single("BlackHole", "Black hole", "Discard traffic at the end of a chain."),
             single("Disturber", "Disturber", "Simulate packet loss, delay or corruption."),
             single("JunkDatagramSender", "Junk datagram sender", "Send additional generated datagrams."),
             single("Template", "Template", "Pass traffic through a development skeleton."),
         }},
    };
}

} // namespace

std::vector<NodeLibraryCategory> build_node_library()
{
    const auto types = waterwall_node_types();
    std::set<std::string_view> remaining(types.begin(), types.end());
    auto library = known_families();
    for (auto& category : library) {
        for (auto& family : category.families) {
            std::erase_if(family.choices, [&](const auto& choice) { return !remaining.erase(choice.type); });
        }
        std::erase_if(category.families, [](const auto& family) { return family.choices.empty(); });
    }
    std::erase_if(library, [](const auto& category) { return category.families.empty(); });

    NodeLibraryCategory other{"Other", {}};
    while (!remaining.empty()) {
        const std::string type(*remaining.begin());
        remaining.erase(remaining.begin());
        // Client sorts before Server, and Connector before Listener.
        if (type.size() > 6 && type.ends_with("Client")) {
            const auto stem = type.substr(0, type.size() - 6);
            if (remaining.erase(stem + "Server")) {
                other.families.push_back(pair(stem, stem, ""));
                continue;
            }
        }
        if (type.size() > 9 && type.ends_with("Connector")) {
            const auto stem = type.substr(0, type.size() - 9);
            if (remaining.erase(stem + "Listener")) {
                other.families.push_back(pair(stem, stem, "", "Listener", "Connector"));
                continue;
            }
        }
        other.families.push_back(single(type, type, ""));
    }
    if (!other.families.empty()) {
        library.push_back(std::move(other));
    }
    return library;
}

} // namespace wave
