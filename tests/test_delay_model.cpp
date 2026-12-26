#include <cmath>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>

#include "DelayModel.h"
#include "Dijkstra.h"
#include "FailureHandler.h"
#include "Graph.h"
#include "RoutingCost.h"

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

bool approxEq(double a, double b, double eps = 1e-12) {
    return std::abs(a - b) < eps;
}

Node makeNode(int id, const std::string& name, double procTime) {
    Node n;
    n.id = id;
    n.name = name;
    n.type = NodeType::ROUTER;
    n.totalPorts = 4;
    n.processingTime = procTime;
    return n;
}

Edge makeEdge(int id, int u, int v, double len = 400.0, double bw = 1000.0, int mtu = 1500, double qDelay = 0.001) {
    Edge e;
    e.id = id;
    e.u = u;
    e.v = v;
    e.mediaType = MediaType::FIBER;
    e.length = len;
    e.bandwidthMbps = bw;
    e.maxSegmentLength = 2000.0;
    e.terrainFactor = 1.0;
    e.mtu = mtu;
    e.currentLoad = 0.0;
    e.queueDelay = qDelay;
    e.isUp = true;
    e.isBuilt = true;
    return e;
}

Packet makePacket(int sizeBytes, PacketType type = PacketType::CONTROL, bool canFrag = true) {
    Packet p;
    p.id = 0;
    p.source = 0;
    p.destination = 1;
    p.sizeBytes = sizeBytes;
    p.type = type;
    p.protocol = Protocol::UDP;
    p.canFragment = canFrag;
    p.newConnection = false;
    return p;
}

} // namespace

int main() {
    std::cout << "=== TEST DELAY MODEL, HOPWEIGHTFN & FAILURE HANDLER ===\n\n";

    // 1. Kiểm thử biên calcFragmentCount (RFC 791, ranh giới 8 Byte)
    std::cout << "[1] Kiem thu bien calcFragmentCount:\n";
    auto checkFrag = [](int sizeBytes, int mtu, bool canFrag, int expected, const std::string& label) {
        int got = DelayModel::calcFragmentCount(sizeBytes, mtu, canFrag);
        std::ostringstream oss;
        oss << "S=" << sizeBytes << ", MTU=" << mtu << ", canFrag=" << canFrag
            << " -> got=" << got << ", expected=" << expected;
        check("calcFragmentCount " + label, got == expected, oss.str());
    };

    checkFrag(500, 1500, false, 1, "S<MTU");
    checkFrag(64, 68, false, 1, "S<MTU=68");
    checkFrag(1500, 1500, false, 1, "S==MTU");
    checkFrag(68, 68, false, 1, "S==MTU=68");
    checkFrag(20, 20, false, 1, "S==MTU=20 (thu tu sizeBytes<=mtu)");
    checkFrag(3000, 1500, true, 3, "S=3000>1500");
    checkFrag(4500, 1500, true, 4, "S=4500>1500");
    // MTU=1005 -> (1005-20)=985 -> P_max=floor(985/8)*8=984
    checkFrag(1004, 1005, true, 1, "MTU=1005, payload=984 (1 manh)");
    checkFrag(1006, 1005, true, 2, "MTU=1005, payload=986 (2 manh)");
    checkFrag(1988, 1005, true, 2, "MTU=1005, payload=1968=2*984 (2 manh)");
    checkFrag(1989, 1005, true, 3, "MTU=1005, payload=1969 (3 manh)");
    // DF enabled
    checkFrag(3000, 1500, false, 0, "DF chan S=3000>1500");
    checkFrag(1501, 1500, false, 0, "DF chan S=1501>1500");
    // Biên không hợp lệ
    checkFrag(19, 1500, true, 0, "S=19<20");
    checkFrag(20, 19, true, 0, "MTU=19<20");
    checkFrag(30, 24, true, 0, "P_max<8 khi phai phan manh");

    // 2. Kiểm thử calculateHopDelay (chỉ cộng thời gian truyền (N-1)*20B header phát sinh)
    std::cout << "\n[2] Kiem thu calculateHopDelay (khong tinh trung dTrans, khong cong dProc cho manh):\n";
    {
        Node nextN = makeNode(1, "R2", 0.00012);
        Edge e = makeEdge(0, 0, 1, 400.0, 1000.0, 1500, 0.001);

        Packet p3000 = makePacket(3000, PacketType::BULK_DATA, true);
        double base3000 = DelayModel::calcBaseDelay(p3000, e, nextN);
        double extra40B = DelayModel::calcTransmissionDelay(2 * 20, e.bandwidthMbps);
        double got3000 = DelayModel::calculateHopDelay(p3000, e, nextN);
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(9)
            << "got=" << got3000 << "s, expected=" << (base3000 + extra40B) << "s";
        check("calculateHopDelay(3000B, 3 manh) = base + dTrans(40B)",
              approxEq(got3000, base3000 + extra40B), oss.str());

        Packet p500 = makePacket(500, PacketType::REAL_TIME, false);
        double base500 = DelayModel::calcBaseDelay(p500, e, nextN);
        double got500 = DelayModel::calculateHopDelay(p500, e, nextN);
        check("calculateHopDelay(500B, 1 manh) = base", approxEq(got500, base500));
    }

    // 3. Kiểm thử HopWeightFn & Dijkstra theo 2 chiều (1 chặng)
    std::cout << "\n[3] Kiem thu HopWeightFn & Dijkstra (2 chieu, nhieu chang, FailureHandler):\n";
    {
        Graph g;
        Node r1 = makeNode(0, "R1", 0.00010);
        Node r3 = makeNode(2, "R3", 0.00015);
        g.addNode(r1);
        g.addNode(r3);
        g.addEdge(makeEdge(2, 0, 2, 450.0, 10000.0, 1500, 0.001));

        Packet pkt = makePacket(500, PacketType::CONTROL, false);
        HopWeightFn w = RoutingCost::makeHopWeightFn(pkt);

        PathResult fwd = dijkstra(g, 0, 2, w, true);
        PathResult rev = dijkstra(g, 2, 0, w, true);
        double diff = fwd.totalCost - rev.totalCost;
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(6)
            << "fwd=" << fwd.totalCost << ", rev=" << rev.totalCost << ", diff=" << diff;
        check("Dijkstra 2 chieu R1(0.10ms) <-> R3(0.15ms) dung nextNode",
              fwd.reachable && rev.reachable && approxEq(diff, 0.00005), oss.str());
    }

    // 4. Kiểm thử nhiều chặng: cộng dProc đúng nút nhận của từng chặng, không cộng nút nguồn
    {
        Graph g;
        Node a = makeNode(0, "A", 0.00010);
        Node b = makeNode(1, "B", 0.00020);
        Node c = makeNode(2, "C", 0.00030);
        g.addNode(a);
        g.addNode(b);
        g.addNode(c);
        Edge eAB = makeEdge(0, 0, 1, 300.0, 1000.0, 1500, 0.001);
        Edge eBC = makeEdge(1, 1, 2, 400.0, 1000.0, 1500, 0.001);
        g.addEdge(eAB);
        g.addEdge(eBC);

        Packet pkt = makePacket(500, PacketType::REAL_TIME, false);
        HopWeightFn w = RoutingCost::makeHopWeightFn(pkt);
        PathResult res = dijkstra(g, 0, 2, w, true);
        double expected = RoutingCost::calculateRoutingCost(pkt, eAB, b) +
                          RoutingCost::calculateRoutingCost(pkt, eBC, c);
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(6)
            << "got=" << res.totalCost << ", expected=" << expected;
        check("Dijkstra nhieu chang A->B->C cong dung dProc(B)+dProc(C)",
              res.reachable && approxEq(res.totalCost, expected), oss.str());
    }

    // 5. Kiểm thử FailureHandler (rerouteIfNeeded & handleFailureEvent) gọi đúng overload HopWeightFn
    {
        Graph g;
        Node s = makeNode(0, "S", 0.0001);
        Node m1 = makeNode(1, "M1", 0.0001); // nhanh nhất
        Node m2 = makeNode(2, "M2", 0.0005); // trung bình
        Node m3 = makeNode(3, "M3", 0.0009); // chậm nhất
        Node t = makeNode(4, "T", 0.0001);
        g.addNode(s); g.addNode(m1); g.addNode(m2); g.addNode(m3); g.addNode(t);

        // Các cạnh có thông số hoàn toàn giống nhau -> chỉ dProc(nextNode) quyết định tuyến
        g.addEdge(makeEdge(0, 0, 1)); g.addEdge(makeEdge(1, 1, 4));
        g.addEdge(makeEdge(2, 0, 2)); g.addEdge(makeEdge(3, 2, 4));
        g.addEdge(makeEdge(4, 0, 3)); g.addEdge(makeEdge(5, 3, 4));

        Packet pkt = makePacket(500, PacketType::CONTROL, false);
        HopWeightFn w = RoutingCost::makeHopWeightFn(pkt);

        PathResult initP = dijkstra(g, 0, 4, w, true);
        bool initOk = initP.reachable && initP.nodes == std::vector<int>({0, 1, 4});
        auto rep = FailureHandler::handleFailureEvent(g, 0, false, initP, 0, 4, w, true);
        bool rerouteOk = rep.reroute.action == FailureHandler::RerouteAction::REROUTED &&
                         rep.reroute.path.nodes == std::vector<int>({0, 2, 4});
        check("FailureHandler handleFailureEvent dung HopWeightFn (S->M1->T => S->M2->T)",
              initOk && rerouteOk,
              "initNode=" + std::to_string(initP.nodes.size() > 1 ? initP.nodes[1] : -1) +
              ", newNode=" + std::to_string(rep.reroute.path.nodes.size() > 1 ? rep.reroute.path.nodes[1] : -1));
    }

    std::cout << "\n=> TONG KET test_delay_model: " << g_pass << " PASS, " << g_fail << " FAIL\n";
    return (g_fail == 0) ? 0 : 1;
}
