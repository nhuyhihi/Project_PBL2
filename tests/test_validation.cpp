#include <iostream>
#include <string>
#include <vector>

#include "Edge.h"
#include "Graph.h"
#include "IOManager.h"
#include "Node.h"
#include "Packet.h"
#include "Validation.h"

namespace {

int g_pass = 0;
int g_fail = 0;

void check(const std::string& name, bool cond, const std::string& detail = "") {
    if (cond) {
        ++g_pass;
        std::cout << "[PASS] " << name << (detail.empty() ? "" : (" | " + detail)) << "\n";
    } else {
        ++g_fail;
        std::cout << "[FAIL] " << name << (detail.empty() ? "" : (" | " + detail)) << "\n";
    }
}

Graph makeBaseNodesGraph() {
    Graph g;
    for (int i = 0; i < 6; ++i) {
        Node n;
        n.id = i;
        n.name = (i < 4) ? ("R" + std::to_string(i + 1)) : ("H" + std::to_string(i - 3));
        n.type = (i < 4) ? NodeType::ROUTER : NodeType::HOST;
        n.totalPorts = (i < 4) ? 4 : 1;
        n.processingTime = 0.0001;
        g.addNode(n);
    }
    return g;
}

Edge makeValidEdge(int id, int u, int v, int mtu) {
    Edge e;
    e.id = id;
    e.u = u;
    e.v = v;
    e.mediaType = MediaType::FIBER;
    e.length = 500.0;
    e.bandwidthMbps = 1000.0;
    e.maxSegmentLength = 2000.0;
    e.terrainFactor = 1.0;
    e.mtu = mtu;
    e.currentLoad = 0.0;
    e.queueDelay = 0.001;
    e.isUp = true;
    return e;
}

Packet makeValidPacket(int id, int src, int dst, int sizeBytes) {
    Packet p;
    p.id = id;
    p.source = src;
    p.destination = dst;
    p.sizeBytes = sizeBytes;
    p.type = PacketType::CONTROL;
    p.protocol = Protocol::TCP;
    p.canFragment = true;
    p.newConnection = false;
    return p;
}

} // namespace

int main() {
    std::cout << "=== TEST VALIDATION & IOMANAGER ===\n\n";

    // 1. Kiểm thử trực tiếp Validation::isValidNode / isValidEdge / isValidPacket
    std::cout << "[1] Kiem thu truc tiep cac ham Validation:\n";
    {
        std::string reason;
        Node badNode;
        badNode.id = 99;
        badNode.name = "INVALID_NODE";
        badNode.type = NodeType::ROUTER;
        badNode.totalPorts = -1;
        badNode.processingTime = 0.0001;
        bool ok = Validation::isValidNode(badNode, reason);
        check("isValidNode(totalPorts=-1)",
              !ok && !reason.empty() && reason.find("totalPorts") != std::string::npos,
              "reason=" + reason);
    }

    Graph nodesOnly = makeBaseNodesGraph();
    {
        std::string reason;
        Edge badV = makeValidEdge(99, 0, 999, 1500);
        bool ok = Validation::isValidEdge(badV, nodesOnly, reason);
        check("isValidEdge(v=999)",
              !ok && !reason.empty() && reason.find("999") != std::string::npos,
              "reason=" + reason);
    }
    {
        std::string reason;
        Edge mtu67 = makeValidEdge(100, 0, 1, 67);
        bool ok = Validation::isValidEdge(mtu67, nodesOnly, reason);
        check("isValidEdge(mtu=67 < 68)",
              !ok && !reason.empty() && reason.find("68") != std::string::npos,
              "reason=" + reason);
    }
    {
        std::string reason;
        Edge mtu0 = makeValidEdge(101, 0, 1, 0);
        bool ok = Validation::isValidEdge(mtu0, nodesOnly, reason);
        check("isValidEdge(mtu=0)",
              !ok && !reason.empty() && reason.find("mtu") != std::string::npos,
              "reason=" + reason);
    }
    {
        std::string reason;
        Edge mtu68 = makeValidEdge(102, 0, 1, 68);
        bool ok = Validation::isValidEdge(mtu68, nodesOnly, reason);
        check("isValidEdge(mtu=68, bien hop le)", ok, ok ? "valid" : ("reason=" + reason));
    }

    {
        std::string reason;
        Packet neg = makeValidPacket(99, 0, 3, -100);
        bool ok = Validation::isValidPacket(neg, nodesOnly, reason);
        check("isValidPacket(sizeBytes=-100)",
              !ok && !reason.empty() && reason.find("sizeBytes") != std::string::npos,
              "reason=" + reason);
    }
    {
        std::string reason;
        Packet tooSmall = makeValidPacket(100, 0, 3, 10);
        bool ok = Validation::isValidPacket(tooSmall, nodesOnly, reason);
        check("isValidPacket(sizeBytes=10 < 20)",
              !ok && !reason.empty() && reason.find("20") != std::string::npos,
              "reason=" + reason);
    }
    {
        std::string reason;
        Packet minOk = makeValidPacket(101, 0, 3, 20);
        bool ok = Validation::isValidPacket(minOk, nodesOnly, reason);
        check("isValidPacket(sizeBytes=20, bien hop le)", ok, ok ? "valid" : ("reason=" + reason));
    }

    // 2. Kiểm thử IOManager nạp dữ liệu mẫu sạch trong data/
    std::cout << "\n[2] Kiem thu IOManager nap du lieu sach tu data/:\n";
    {
        Graph g;
        std::vector<Packet> pkts;
        bool rn = IOManager::loadNodes("data/nodes.txt", g);
        bool re = IOManager::loadEdges("data/edges.txt", g);
        bool rp = IOManager::loadPackets("data/packets.txt", pkts, &g);
        check("IOManager loadNodes(data/nodes.txt)", rn && g.V() == 6, "V=" + std::to_string(g.V()));
        check("IOManager loadEdges(data/edges.txt)", re && g.E() == 9, "E=" + std::to_string(g.E()));
        check("IOManager loadPackets(data/packets.txt)", rp && pkts.size() == 7, "packets=" + std::to_string(pkts.size()));
    }

    // 3. Kiểm thử IOManager nạp tệp dữ liệu lỗi trong tests/data/ đúng bối cảnh
    std::cout << "\n[3] Kiem thu IOManager bo qua ban ghi loi (tests/data/invalid_*.txt):\n";
    {
        Graph emptyG;
        bool ok = IOManager::loadNodes("tests/data/invalid_nodes.txt", emptyG);
        check("IOManager loadNodes(invalid_nodes.txt -> Graph rong)",
              ok && emptyG.V() == 0,
              "opened=" + std::to_string(ok) + ", V=" + std::to_string(emptyG.V()));
    }
    {
        Graph gWithNodes = makeBaseNodesGraph();
        bool ok = IOManager::loadEdges("tests/data/invalid_edges.txt", gWithNodes);
        check("IOManager loadEdges(invalid_edges.txt -> Graph co 6 nut)",
              ok && gWithNodes.E() == 0,
              "opened=" + std::to_string(ok) + ", E=" + std::to_string(gWithNodes.E()));
    }
    {
        Graph gWithNodes = makeBaseNodesGraph();
        std::vector<Packet> emptyPkts;
        bool ok = IOManager::loadPackets("tests/data/invalid_packets.txt", emptyPkts, &gWithNodes);
        check("IOManager loadPackets(invalid_packets.txt -> Graph co nut hop le)",
              ok && emptyPkts.empty(),
              "opened=" + std::to_string(ok) + ", packets=" + std::to_string(emptyPkts.size()));
    }

    std::cout << "\n=> TONG KET test_validation: " << g_pass << " PASS, " << g_fail << " FAIL\n";
    return (g_fail == 0) ? 0 : 1;
}
