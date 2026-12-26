#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <queue>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "Config.h"
#include "Connectivity.h"
#include "CostModel.h"
#include "DSU.h"
#include "DelayModel.h"
#include "Dijkstra.h"
#include "FailureHandler.h"
#include "Graph.h"
#include "IOManager.h"
#include "Kruskal.h"
#include "RoutingCost.h"
#include "Simulator.h"
#include "Validation.h"

namespace {

// Giống hệt hàm sinh đồ thị trong tests/benchmark_algorithms.cpp
Graph generateValidNetworkGraph(int numNodes, int numEdges, uint32_t seed) {
    std::mt19937 rng(seed);
    Graph g;

    for (int i = 0; i < numNodes; ++i) {
        Node n;
        n.id = i;
        n.name = "N" + std::to_string(i);
        n.type = (i % 10 == 9) ? NodeType::HOST : NodeType::ROUTER;
        n.totalPorts = 4;
        n.usedPorts = 0;
        n.processingTime = 0.0001;
        g.addNode(n);
    }

    std::set<std::pair<int, int>> existingEdges;
    std::vector<std::pair<int, int>> edgePairs;
    edgePairs.reserve(numEdges);

    auto addUniquePair = [&](int u, int v) -> bool {
        if (u == v) return false;
        int a = std::min(u, v);
        int b = std::max(u, v);
        if (existingEdges.count({a, b})) return false;
        existingEdges.insert({a, b});
        edgePairs.push_back({u, v});
        return true;
    };

    const int window = std::max(5, numNodes / 15);
    for (int i = 1; i < numNodes; ++i) {
        int low = std::max(0, i - window);
        std::uniform_int_distribution<int> parentDist(low, i - 1);
        int p = parentDist(rng);
        addUniquePair(p, i);
    }

    std::uniform_int_distribution<int> nodeDist(0, numNodes - 1);
    while (static_cast<int>(edgePairs.size()) < numEdges) {
        int u = nodeDist(rng);
        int v = nodeDist(rng);
        if ((u == 0 && v == numNodes - 1) || (u == numNodes - 1 && v == 0)) {
            continue;
        }
        addUniquePair(u, v);
    }

    std::vector<int> degree(numNodes, 0);
    for (const auto& pr : edgePairs) {
        degree[pr.first]++;
        degree[pr.second]++;
    }
    for (int i = 0; i < numNodes; ++i) {
        g.getNode(i).totalPorts = std::max(4, degree[i] + 2);
    }

    std::uniform_real_distribution<double> fiberLenDist(100.0, 1600.0);
    std::uniform_real_distribution<double> copperLenDist(20.0, 90.0);
    std::uniform_real_distribution<double> terrainDist(1.0, 1.5);
    std::uniform_real_distribution<double> loadDist(0.10, 0.65);

    for (int id = 0; id < static_cast<int>(edgePairs.size()); ++id) {
        Edge e;
        e.id = id;
        e.u = edgePairs[id].first;
        e.v = edgePairs[id].second;

        if (id % 5 != 0) {
            e.mediaType = MediaType::FIBER;
            e.length = std::round(fiberLenDist(rng));
            e.maxSegmentLength = 2000.0;
            e.bandwidthMbps = (id % 2 == 0) ? 1000.0 : 10000.0;
            e.terrainFactor = std::round(terrainDist(rng) * 10.0) / 10.0;
            e.queueDelay = 0.001;
        } else {
            e.mediaType = MediaType::COPPER;
            e.length = std::round(copperLenDist(rng));
            e.maxSegmentLength = 100.0;
            e.bandwidthMbps = 100.0;
            e.terrainFactor = 1.0;
            e.queueDelay = 0.002;
        }

        e.mtu = 1500;
        e.currentLoad = std::round(loadDist(rng) * 100.0) / 100.0;
        e.isUp = true;
        e.isBuilt = false;
        e.isBackup = false;

        g.addEdge(e);
    }

    return g;
}

std::string formatRouteNames(const Graph& g, const std::vector<int>& nodes) {
    if (nodes.empty()) return "(none)";
    std::ostringstream oss;
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (i > 0) oss << "->";
        const std::string& name = g.getNode(nodes[i]).name;
        oss << (name.empty() ? std::to_string(nodes[i]) : name);
    }
    return oss.str();
}

std::string formatEdgeIds(const std::vector<int>& ids) {
    std::ostringstream oss;
    for (size_t i = 0; i < ids.size(); ++i) {
        if (i > 0) oss << ",";
        oss << "#" << ids[i];
    }
    return oss.str();
}

double pathPhysicalLength(const Graph& g, const PathResult& p) {
    double sum = 0.0;
    for (int eid : p.edges) {
        sum += g.getEdge(eid).length;
    }
    return sum;
}

// Cô lập riêng tác động của hệ số phạt tắc nghẽn: giữ nguyên toàn bộ dTrans, dProp, dProc(nextNode),
// queueDelay nền, bộ trọng số QoS và điều kiện MTU/phân mảnh, chỉ đặt k_tải = 1.0.
double qosNoCongestionWeight(const Packet& pkt, const Edge& e, const Node& nextNode) {
    if (!e.isUp) return Config::INF;
    int fragments = DelayModel::calcFragmentCount(pkt.sizeBytes, e.mtu, pkt.canFragment);
    if (fragments == 0) return Config::INF;
    const Config::QoSWeight* w = nullptr;
    switch (pkt.type) {
        case PacketType::REAL_TIME: w = &Config::QOS_WEIGHT_REAL_TIME; break;
        case PacketType::BULK_DATA: w = &Config::QOS_WEIGHT_BULK_DATA; break;
        case PacketType::CONTROL:   w = &Config::QOS_WEIGHT_CONTROL;   break;
        default:                    w = &Config::QOS_WEIGHT_CONTROL;   break;
    }
    double dTrans = DelayModel::calcTransmissionDelay(pkt.sizeBytes, e.bandwidthMbps);
    double propSpeed = (e.mediaType == MediaType::WIRELESS)
                           ? Config::SPEED_OF_LIGHT_AIR
                           : Config::SPEED_OF_LIGHT_FIBER;
    double dProp = DelayModel::calcPropagationDelay(e.length, propSpeed);
    double dProc = DelayModel::calcProcessingDelay(nextNode);
    double dQueueBase = e.queueDelay; // k_tải = 1.0 (không nhân congestionPenalty)
    double fragmentPenalty = (fragments > 1)
                                 ? (fragments - 1) * Config::FRAGMENT_PENALTY_PER_EXTRA
                                 : 0.0;
    return w->wTrans * dTrans + w->wProp * dProp + w->wProc * dProc + w->wQueue * dQueueBase + fragmentPenalty;
}

struct TreeIndexLite {
    std::unordered_map<int, int> comp;
    std::unordered_map<int, int> depth;
    std::unordered_map<int, int> parentNode;
    std::unordered_map<int, int> parentEdge;

    TreeIndexLite(const Graph& g, const std::vector<int>& treeEdges) {
        std::unordered_map<int, std::vector<int>> adj;
        for (int id : treeEdges) {
            const Edge& e = g.getEdge(id);
            adj[e.u].push_back(id);
            adj[e.v].push_back(id);
        }
        int c = 0;
        for (int s : g.nodeIds()) {
            if (comp.count(s)) continue;
            std::queue<int> q;
            q.push(s);
            comp[s] = c;
            depth[s] = 0;
            while (!q.empty()) {
                int x = q.front();
                q.pop();
                for (int id : adj[x]) {
                    int y = g.otherEndpoint(x, id);
                    if (comp.count(y)) continue;
                    comp[y] = c;
                    depth[y] = depth[x] + 1;
                    parentNode[y] = x;
                    parentEdge[y] = id;
                    q.push(y);
                }
            }
            ++c;
        }
    }

    std::vector<int> pathEdges(int u, int v) const {
        std::vector<int> out;
        while (u != v) {
            if (depth.at(u) >= depth.at(v)) {
                out.push_back(parentEdge.at(u));
                u = parentNode.at(u);
            } else {
                out.push_back(parentEdge.at(v));
                v = parentNode.at(v);
            }
        }
        return out;
    }
};

// Chiến lược đối chứng: cùng tập ứng viên, cùng sắp xếp chi phí tăng dần,
// cùng kiểm tra cổng và cùng thành phần liên thông, nhưng KHÔNG xét addsCoverage.
BackupResult selectCheapestBackupNoCoverage(Graph& g, const MSTResult& mst, int k, const CostFn& cost) {
    BackupResult result;
    result.treeEdges = static_cast<int>(mst.edgeIds.size());
    if (k <= 0 || mst.edgeIds.empty()) return result;

    TreeIndexLite tree(g, mst.edgeIds);
    std::unordered_map<int, bool> covered;

    std::vector<int> candidates;
    for (int id : g.edgeIds()) {
        const Edge& e = g.getEdge(id);
        if (!e.isBuilt && e.isUp && Validation::isStaticFeasible(e)) candidates.push_back(id);
    }
    std::sort(candidates.begin(), candidates.end(), [&](int x, int y) {
        return compareEdges(g.getEdge(x), g.getEdge(y), cost);
    });

    for (int id : candidates) {
        if (static_cast<int>(result.edgeIds.size()) >= k) break;
        Edge& e = g.getEdge(id);
        if (!Validation::checkPortCapacity(g.getNode(e.u)) || !Validation::checkPortCapacity(g.getNode(e.v))) continue;
        if (tree.comp.at(e.u) != tree.comp.at(e.v)) continue;

        std::vector<int> path = tree.pathEdges(e.u, e.v);
        for (int t : path) covered[t] = true;
        g.getNode(e.u).usedPorts++;
        g.getNode(e.v).usedPorts++;
        e.isBuilt = true;
        e.isBackup = true;
        result.edgeIds.push_back(id);
        result.totalCost += cost(e);
    }

    for (int t : mst.edgeIds) if (covered[t]) ++result.protectedTreeEdges;
    return result;
}

void runRoutingComparisonOnGraph(const std::string& title, const Graph& g, int src, int dst, const Packet& pkt) {
    struct Strategy {
        std::string name;
        HopWeightFn weight;
    };

    std::vector<Strategy> strategies = {
        {"Dijkstra QoS (de xuat)",      RoutingCost::makeHopWeightFn(pkt)},
        {"Dijkstra QoS (ko phat nghen)", [&pkt](const Edge& e, const Node& nextNode) { return qosNoCongestionWeight(pkt, e, nextNode); }},
        {"Dijkstra khoang cach",        [](const Edge& e, const Node&) { return lengthWeight(e); }},
        {"Dijkstra so chang",           [](const Edge&, const Node&) { return 1.0; }}
    };

    std::cout << "  [" << title << "] Pkt #" << pkt.id
              << " (" << pkt.sizeBytes << "B, "
              << (pkt.type == PacketType::REAL_TIME ? "REAL_TIME" : (pkt.type == PacketType::BULK_DATA ? "BULK_DATA" : "CONTROL"))
              << ", " << (pkt.protocol == Protocol::TCP ? "TCP" : "UDP")
              << ", frag=" << (pkt.canFragment ? "true" : "false") << ")\n";
    std::cout << "    " << std::left << std::setw(30) << "Phuong an"
              << " | " << std::setw(6) << "Hops"
              << " | " << std::setw(9) << "Dai (m)"
              << " | " << std::setw(12) << "Tre thuc(ms)"
              << " | " << std::setw(6) << "Manh"
              << " | " << "Tuyen\n";
    std::cout << "    " << std::string(99, '-') << "\n";

    for (const auto& st : strategies) {
        PathResult p = dijkstra(g, src, dst, st.weight, true);
        SimulationResult sr = Simulator::evaluatePacket(pkt, p, g);
        std::cout << "    " << std::left << std::setw(30) << st.name
                  << " | " << std::right << std::setw(6) << (p.reachable ? std::to_string(p.hopCount) : "-")
                  << " | " << std::right << std::setw(9) << std::fixed << std::setprecision(0)
                  << (p.reachable ? pathPhysicalLength(g, p) : 0.0)
                  << " | " << std::right << std::setw(12) << std::fixed << std::setprecision(3)
                  << (sr.success ? sr.totalDelay * 1000.0 : -1.0)
                  << " | " << std::right << std::setw(6) << (sr.success ? sr.fragmentCount : 0)
                  << " | " << (sr.success ? formatRouteNames(g, p.nodes) : ("DROP:" + sr.failReason))
                  << "\n";
    }
    std::cout << "\n";
}

void runBackupComparison(const std::string& label, const Graph& baseGraph, const CostFn& costFn,
                         const std::vector<int>& ks, bool includeSingleFailureTiming = false) {
    std::cout << "-------------------------------------------------------------------------------------------------\n";
    std::cout << "Bo du lieu: " << label
              << " (V=" << baseGraph.V() << ", E=" << baseGraph.E() << ")\n";
    Graph mstBase = baseGraph;
    MSTResult mst = buildMST(mstBase, costFn);
    int candCount = 0;
    for (int id : mstBase.edgeIds()) {
        const Edge& e = mstBase.getEdge(id);
        if (!e.isBuilt && e.isUp && Validation::isStaticFeasible(e)) candCount++;
    }
    std::cout << "  MST: connected=" << (mst.connected ? "TRUE" : "FALSE")
              << ", treeEdges=" << mst.edgeIds.size()
              << ", mstCost=" << std::fixed << std::setprecision(0) << mst.totalCost
              << ", E_cand=" << candCount << "\n";

    std::cout << std::left << std::setw(4) << "k"
              << " | " << std::setw(22) << "Chien luoc"
              << " | " << std::right << std::setw(5) << "Chon"
              << " | " << std::setw(11) << "Chi phi"
              << " | " << std::setw(11) << "Bao ve"
              << " | " << std::setw(11) << "Lien thong"
              << " | " << std::setw(9) << "R TB(%)"
              << " | " << "Danh sach canh\n";
    std::cout << std::string(110, '-') << "\n";

    for (int k : ks) {
        Graph gCov = mstBase;
        BackupResult bCov = selectBackupLinks(gCov, mst, k, costFn);

        Graph gNoCov = mstBase;
        BackupResult bNoCov = selectCheapestBackupNoCoverage(gNoCov, mst, k, costFn);

        auto t0 = std::chrono::steady_clock::now();
        auto repCov = Connectivity::compareSingleFailures(mstBase, mst.edgeIds, bCov.edgeIds);
        auto repNoCov = Connectivity::compareSingleFailures(mstBase, mst.edgeIds, bNoCov.edgeIds);
        auto t1 = std::chrono::steady_clock::now();

        auto printRow = [&](const std::string& name, const BackupResult& b, const Connectivity::FaultToleranceReport& rep) {
            std::ostringstream prot, surv;
            prot << b.protectedTreeEdges << "/" << b.treeEdges;
            surv << rep.survivedWithBackup << "/" << rep.rows.size();
            std::string edgesStr = (b.edgeIds.size() <= 12)
                                       ? formatEdgeIds(b.edgeIds)
                                       : ("(" + std::to_string(b.edgeIds.size()) + " canh)");
            std::cout << std::left << std::setw(4) << k
                      << " | " << std::setw(22) << name
                      << " | " << std::right << std::setw(5) << b.edgeIds.size()
                      << " | " << std::setw(11) << std::fixed << std::setprecision(0) << b.totalCost
                      << " | " << std::setw(11) << prot.str()
                      << " | " << std::setw(11) << surv.str()
                      << " | " << std::setw(9) << std::fixed << std::setprecision(2) << (rep.avgWithBackup * 100.0)
                      << " | " << edgesStr << "\n";
        };

        printRow("De xuat (co xet phu)", bCov, repCov);
        printRow("Doi chung (re nhat)",  bNoCov, repNoCov);

        if (k == ks.front()) {
            std::cout << "  (Ghi chu chi MST: avgMstOnly=" << std::fixed << std::setprecision(2)
                      << (repCov.avgMstOnly * 100.0) << "%, survivedMstOnly="
                      << repCov.survivedMstOnly << "/" << repCov.rows.size() << ")\n";
        }
        if (includeSingleFailureTiming) {
            double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
            std::cout << "  (Thoi gian compareSingleFailures cho k=" << k << ": " << std::fixed << std::setprecision(1) << ms << " ms)\n";
        }
    }
    std::cout << "\n";
}

} // namespace

int main() {
    CostModel costModel;
    if (!costModel.loadPricing("data/pricing.txt")) {
        std::cerr << "Khong doc duoc data/pricing.txt\n";
        return 1;
    }
    CostFn costFn = [&](const Edge& e) {
        return costModel.calculateCablingCost(e).total;
    };

    std::cout << "====================================================================\n";
    std::cout << "  PHAN A: KIEM THU CHUC NANG HE THONG (TC01 - TC08)\n";
    std::cout << "====================================================================\n";

    Graph rawGraph;
    std::vector<Packet> packets;
    std::cout << "[Nap du lieu mau - kiem tra Validation]\n";
    IOManager::loadNodes("data/nodes.txt", rawGraph);
    IOManager::loadEdges("data/edges.txt", rawGraph);
    IOManager::loadPackets("data/packets.txt", packets, &rawGraph);
    std::cout << "-> So nut hop le: " << rawGraph.V()
              << ", so canh hop le: " << rawGraph.E()
              << ", so goi tin hop le: " << packets.size() << "\n\n";

    int passCount = 0;
    auto reportTC = [&](const std::string& id, const std::string& name, bool ok, const std::string& actual) {
        if (ok) passCount++;
        std::cout << "[" << (ok ? "PASS" : "FAIL") << "] " << id << " - " << name << "\n"
                  << "       Thuc te: " << actual << "\n";
    };

    // TC01: Kruskal có ràng buộc (hợp lệ)
    Graph mstGraph = rawGraph;
    std::vector<Rejection> rejections;
    MSTResult mstRes = buildMST(mstGraph, costFn, &rejections);
    std::vector<int> expectedMstEdges = {6, 7, 4, 0, 1};
    bool tc01 = mstRes.connected &&
                mstRes.edgeIds == expectedMstEdges &&
                std::abs(mstRes.totalCost - 6544.0) < 1e-6;
    {
        std::ostringstream oss;
        oss << "connected=" << (mstRes.connected ? "true" : "false")
            << ", edges=[" << formatEdgeIds(mstRes.edgeIds) << "]"
            << ", totalCost=" << std::fixed << std::setprecision(1) << mstRes.totalCost << " DV";
        reportTC("TC01", "Quy hoach cay khung (Kruskal co rang buoc)", tc01, oss.str());
    }

    // TC02: Kiểm tra ràng buộc TOO_LONG
    bool foundTooLong = false;
    std::string edge8Reason = "NOT_IN_REJECTIONS";
    for (const auto& r : rejections) {
        if (r.edgeId == 8) {
            edge8Reason = toString(r.reason);
            foundTooLong = (r.reason == RejectReason::TOO_LONG);
        }
    }
    reportTC("TC02", "Kiem tra chieu dai cap (TOO_LONG)", foundTooLong,
             "Edge #8 (COPPER 130m > 100m) bi loai voi ly do " + edge8Reason);

    // TC03: Kiểm tra ràng buộc NO_PORT (đồ thị 3 nút A-B-C, B có totalPorts=1)
    {
        Graph portGraph;
        Node a; a.id = 0; a.name = "A"; a.type = NodeType::ROUTER; a.totalPorts = 2; a.processingTime = 0.0001;
        Node b; b.id = 1; b.name = "B"; b.type = NodeType::ROUTER; b.totalPorts = 1; b.processingTime = 0.0001;
        Node c; c.id = 2; c.name = "C"; c.type = NodeType::ROUTER; c.totalPorts = 2; c.processingTime = 0.0001;
        portGraph.addNode(a); portGraph.addNode(b); portGraph.addNode(c);

        Edge e0; e0.id = 0; e0.u = 0; e0.v = 1; e0.mediaType = MediaType::COPPER; e0.length = 20.0; e0.maxSegmentLength = 100.0; e0.bandwidthMbps = 100.0; e0.terrainFactor = 1.0; e0.isUp = true;
        Edge e1; e1.id = 1; e1.u = 1; e1.v = 2; e1.mediaType = MediaType::COPPER; e1.length = 40.0; e1.maxSegmentLength = 100.0; e1.bandwidthMbps = 100.0; e1.terrainFactor = 1.0; e1.isUp = true;
        portGraph.addEdge(e0); portGraph.addEdge(e1);

        std::vector<Rejection> portRej;
        MSTResult portMst = buildMST(portGraph, costFn, &portRej);
        std::string rStr = "NOT_FOUND";
        bool noPortOk = false;
        for (const auto& r : portRej) {
            if (r.edgeId == 1) {
                rStr = toString(r.reason);
                noPortOk = (r.reason == RejectReason::NO_PORT);
            }
        }
        bool tc03 = (!portMst.connected) && noPortOk && portMst.edgeIds.size() == 1 && portMst.edgeIds[0] == 0;
        std::ostringstream oss;
        oss << "connected=" << (portMst.connected ? "true" : "false")
            << ", chon Edge #" << (portMst.edgeIds.empty() ? -1 : portMst.edgeIds[0])
            << ", loai Edge #1 (B-C) voi ly do " << rStr;
        reportTC("TC03", "Kiem tra so cong thiet bi (NO_PORT)", tc03, oss.str());
    }

    // Also note what happens on sample graph if Edge #10 (R2-H1, 50m) is added
    {
        Graph gExtra = rawGraph;
        Edge e10; e10.id = 10; e10.u = 1; e10.v = 4; e10.mediaType = MediaType::COPPER;
        e10.length = 50.0; e10.maxSegmentLength = 100.0; e10.bandwidthMbps = 100.0; e10.terrainFactor = 1.0; e10.isUp = true;
        gExtra.addEdge(e10);
        std::vector<Rejection> extraRej;
        buildMST(gExtra, costFn, &extraRej);
        for (const auto& r : extraRej) {
            if (r.edgeId == 10) {
                std::cout << "       (Ghi chu phu mang mau + Edge #10 R2-H1 50m: bi loai voi ly do "
                          << toString(r.reason) << " do checkEdge kiem tra CYCLE truoc NO_PORT)\n";
            }
        }
    }

    // TC04: Chọn cáp dự phòng (k = 2)
    Graph backupGraph = mstGraph;
    BackupResult bkRes = selectBackupLinks(backupGraph, mstRes, DEFAULT_BACKUP_LINKS, costFn);
    auto ftRep = Connectivity::compareSingleFailures(mstGraph, mstRes.edgeIds, bkRes.edgeIds);
    std::vector<int> expectedBk = {2, 3};
    bool tc04 = bkRes.edgeIds == expectedBk &&
                std::abs(bkRes.totalCost - 5896.0) < 1e-6 &&
                bkRes.protectedTreeEdges == 3 &&
                bkRes.treeEdges == 5 &&
                std::abs(ftRep.avgMstOnly * 100.0 - 58.6666667) < 0.1 &&
                std::abs(ftRep.avgWithBackup * 100.0 - 86.6666667) < 0.1;
    {
        std::ostringstream oss;
        oss << "edges=[" << formatEdgeIds(bkRes.edgeIds) << "]"
            << ", cost=" << std::fixed << std::setprecision(1) << bkRes.totalCost << " DV"
            << ", protected=" << bkRes.protectedTreeEdges << "/" << bkRes.treeEdges
            << ", avgMstOnly=" << std::setprecision(1) << (ftRep.avgMstOnly * 100.0) << "%"
            << ", avgWithBackup=" << (ftRep.avgWithBackup * 100.0) << "%"
            << ", survived=" << ftRep.survivedMstOnly << "/5 -> " << ftRep.survivedWithBackup << "/5";
        reportTC("TC04", "Chon cap du phong (k=2) va danh gia chiu loi", tc04, oss.str());
    }

    // TC05: Kiểm tra MTU, phân mảnh (Pkt #1) và chặn cờ DF (Pkt #6)
    auto findPkt = [&](int id) -> const Packet& {
        for (const auto& p : packets) if (p.id == id) return p;
        return packets.front();
    };
    const Packet& pkt0 = findPkt(0);
    const Packet& pkt1 = findPkt(1);
    const Packet& pkt4 = findPkt(4);
    const Packet& pkt6 = findPkt(6);

    // In trước lộ trình & độ trễ thực tế của 4 gói đại diện với công thức mới
    std::cout << "\n[Ket qua thuc te 4 goi dai dien voi cong thuc moi (truoc TC05/TC06)]\n";
    for (int id : {0, 1, 4, 6}) {
        const Packet& px = findPkt(id);
        PathResult rx = dijkstra(backupGraph, px.source, px.destination, px, true);
        SimulationResult sx = Simulator::evaluatePacket(px, rx, backupGraph);
        std::cout << "  * Pkt #" << id << ": reachable=" << (rx.reachable ? "true" : "false");
        if (rx.reachable) {
            std::cout << ", route=" << formatRouteNames(backupGraph, rx.nodes)
                      << ", edges=[" << formatEdgeIds(rx.edges) << "]"
                      << ", hops=" << rx.hopCount
                      << ", frags=" << sx.fragmentCount
                      << ", delay=" << std::fixed << std::setprecision(6) << (sx.totalDelay * 1000.0) << " ms"
                      << ", routingCost=" << std::setprecision(6) << rx.totalCost << "\n";
        } else {
            std::cout << " (khong co duong hop le)\n";
        }
    }
    std::cout << "\n";

    PathResult p1 = dijkstra(backupGraph, pkt1.source, pkt1.destination, pkt1, true);
    SimulationResult s1 = Simulator::evaluatePacket(pkt1, p1, backupGraph);

    PathResult p6 = dijkstra(backupGraph, pkt6.source, pkt6.destination, pkt6, true);
    // Đánh giá trực tiếp trên tuyến R1->R3->R4 (Edge #2, #3) để xác nhận failReason
    PathResult routeVia2;
    routeVia2.reachable = true;
    routeVia2.nodes = {0, 2, 3};
    routeVia2.edges = {2, 3};
    routeVia2.hopCount = 2;
    SimulationResult s6OnRoute = Simulator::evaluatePacket(pkt6, routeVia2, backupGraph);

    bool tc05 = p1.reachable && s1.success && s1.fragmentCount == 3 &&
                !p6.reachable &&
                !s6OnRoute.success && s6OnRoute.failReason == "DF_BLOCKED_BY_MTU_AT_EDGE_2";
    {
        std::ostringstream oss;
        oss << "Pkt#1(frag=1): reachable=" << p1.reachable
            << ", route=" << formatRouteNames(backupGraph, p1.nodes)
            << ", frags=" << s1.fragmentCount
            << ", delay=" << std::fixed << std::setprecision(6) << (s1.totalDelay * 1000.0) << "ms"
            << " | Pkt#6(frag=0): dijkstra.reachable=" << p6.reachable
            << ", evaluatePacket(R1->R3->R4)=" << s6OnRoute.failReason;
        reportTC("TC05", "Kiem tra MTU, phan manh (Pkt#1) va co DF (Pkt#6)", tc05, oss.str());
    }

    // TC06: Xử lý sự cố cắt cáp và tái định tuyến (chọn động cạnh thực sự nằm trên tuyến hiện tại)
    {
        auto containsEdge = [](const PathResult& p, int eid) {
            return std::find(p.edges.begin(), p.edges.end(), eid) != p.edges.end();
        };
        auto runDynamicCutTest = [&](const Packet& pkt) -> std::pair<bool, std::string> {
            Graph failG = backupGraph;
            HopWeightFn w = RoutingCost::makeHopWeightFn(pkt);
            PathResult initP = dijkstra(failG, pkt.source, pkt.destination, w, true);
            if (!initP.reachable || initP.edges.empty()) {
                return {false, "Khong co duong ban dau"};
            }
            int cut1 = initP.edges.front();
            auto rep1 = FailureHandler::handleFailureEvent(failG, cut1, false, initP, pkt.source, pkt.destination, w, true);
            bool ok1 = containsEdge(initP, cut1) &&
                       rep1.reroute.action == FailureHandler::RerouteAction::REROUTED &&
                       rep1.reroute.path.reachable &&
                       !containsEdge(rep1.reroute.path, cut1);

            bool ok2 = false;
            int cut2 = -1;
            FailureHandler::FailureReport rep2;
            if (rep1.reroute.path.reachable && !rep1.reroute.path.edges.empty()) {
                cut2 = rep1.reroute.path.edges.back();
                rep2 = FailureHandler::handleFailureEvent(failG, cut2, false, rep1.reroute.path, pkt.source, pkt.destination, w, true);
                ok2 = containsEdge(rep1.reroute.path, cut2) &&
                      rep2.reroute.action == FailureHandler::RerouteAction::REROUTED &&
                      rep2.reroute.path.reachable &&
                      !containsEdge(rep2.reroute.path, cut1) &&
                      !containsEdge(rep2.reroute.path, cut2);
            }
            std::ostringstream oss;
            oss << "Pkt#" << pkt.id
                << ": Ban dau=" << formatRouteNames(failG, initP.nodes)
                << " [" << formatEdgeIds(initP.edges) << "]"
                << " | Cat #" << cut1 << ": " << FailureHandler::toString(rep1.reroute.action)
                << " -> " << formatRouteNames(failG, rep1.reroute.path.nodes)
                << " (" << rep1.reroute.path.hopCount << " hops)"
                << " | Cat them #" << cut2 << ": " << FailureHandler::toString(rep2.reroute.action)
                << " -> " << formatRouteNames(failG, rep2.reroute.path.nodes)
                << " (" << rep2.reroute.path.hopCount << " hops)";
            return {ok1 && ok2, oss.str()};
        };

        auto res0 = runDynamicCutTest(pkt0);
        auto res1 = runDynamicCutTest(pkt1);
        reportTC("TC06", "Xu ly su co cat cap va tai dinh tuyen (BFS + Dijkstra)",
                 res0.first && res1.first, res0.second + " || " + res1.second);
    }

    // TC07: Kiểm tra liên thông khi cắt Edge #6 (cô lập H1)
    {
        Graph isoG = backupGraph;
        FailureHandler::setLinkState(isoG, 6, false);
        auto comps = Connectivity::connectedComponents(isoG, true);
        bool netConn = Connectivity::isNetworkConnected(isoG, true);
        auto pc = Connectivity::pairConnectivity(isoG, true);
        bool tc07 = (!netConn) && comps.size() == 2 &&
                    pc.connectedPairs == 10 && pc.totalPairs == 15;
        std::ostringstream oss;
        oss << "networkConnected=" << (netConn ? "true" : "false")
            << ", components=" << comps.size() << " ([";
        for (size_t i = 0; i < comps.size(); ++i) {
            if (i > 0) oss << "], [";
            for (size_t j = 0; j < comps[i].size(); ++j) {
                if (j > 0) oss << ",";
                oss << comps[i][j];
            }
        }
        oss << "]), pairs=" << pc.connectedPairs << "/" << pc.totalPairs
            << " (" << std::fixed << std::setprecision(1) << (pc.ratio * 100.0) << "%)";
        reportTC("TC07", "Kiem tra lien thong khi co lap nut H1", tc07, oss.str());
    }

    // TC08: Lưu và khôi phục trạng thái mạng (đúng format main.cpp)
    {
        const std::string tmpFile = "data/_test_saved_network.txt";
        Graph saveG = backupGraph;
        saveG.getEdge(2).isUp = false;

        std::ofstream out(tmpFile);
        out << "# CAU HINH TRANG THAI MANG DA LUU (PBL2)\n";
        out << "# edgeId u v length isUp\n";
        for (int eId : saveG.edgeIds()) {
            const Edge& e = saveG.getEdge(eId);
            out << e.id << " " << e.u << " " << e.v << " " << e.length << " " << (e.isUp ? 1 : 0) << "\n";
        }
        out.close();

        Graph restoredG = backupGraph;
        std::ifstream in(tmpFile);
        std::string line;
        int restoredCount = 0;
        while (std::getline(in, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream iss(line);
            int eId, u, v, isUpVal;
            double len;
            if (iss >> eId >> u >> v >> len >> isUpVal) {
                if (restoredG.hasEdge(eId)) {
                    restoredG.getEdge(eId).isUp = (isUpVal != 0);
                    restoredCount++;
                }
            }
        }
        in.close();
        std::filesystem::remove(tmpFile);

        bool allMatch = (restoredCount == 9) && (!restoredG.getEdge(2).isUp);
        for (int eId : restoredG.edgeIds()) {
            if (eId != 2 && !restoredG.getEdge(eId).isUp) allMatch = false;
        }
        bool tmpRemoved = !std::filesystem::exists(tmpFile);
        std::ostringstream oss;
        oss << "restored=" << restoredCount << "/9, Edge#2.isUp=" << (restoredG.getEdge(2).isUp ? "true" : "false")
            << ", cac canh con lai=true, da xoa file tam=" << (tmpRemoved ? "true" : "false");
        reportTC("TC08", "Luu va khoi phuc trang thai mang", allMatch && tmpRemoved, oss.str());
    }

    // Extra reference info for Pkt#0 and Pkt#4 baseline delays
    {
        PathResult p0 = dijkstra(backupGraph, pkt0.source, pkt0.destination, pkt0, true);
        SimulationResult s0 = Simulator::evaluatePacket(pkt0, p0, backupGraph);
        PathResult p4 = dijkstra(backupGraph, pkt4.source, pkt4.destination, pkt4, true);
        SimulationResult s4 = Simulator::evaluatePacket(pkt4, p4, backupGraph);
        std::cout << "\n[Tham chieu mang mau] Pkt#0: " << formatRouteNames(backupGraph, p0.nodes)
                  << " (" << std::fixed << std::setprecision(3) << s0.totalDelay * 1000.0 << " ms)"
                  << " | Pkt#4 (TCP+newConn): " << formatRouteNames(backupGraph, p4.nodes)
                  << " (" << s4.totalDelay * 1000.0 << " ms)\n";
    }
    std::cout << "=> TONG KET PHAN A: " << passCount << "/8 ca kiem thu PASS\n\n";

    std::cout << "====================================================================\n";
    std::cout << "  PHAN B: PHEP THU 1 - SO SANH THUAT TOAN DINH TUYEN (CUNG DO TRE)\n";
    std::cout << "====================================================================\n\n";

    // Tinh huong 1A: Mang mau, nghen tren Edge #0 (R1-R2, tuyen ngan nhat theo khoang cach 900m)
    std::cout << "--- Tinh huong 1A: Mang mau, tang tai tren Edge #0 (R1-R2, duong khoang cach ngan nhat 900m) ---\n";
    for (double load : {0.0, 0.40, 0.85, 0.95, 1.00}) {
        Graph g = backupGraph;
        g.getEdge(0).currentLoad = load;
        std::ostringstream t;
        t << "Edge#0 load=" << std::fixed << std::setprecision(0) << (load * 100.0) << "%";
        runRoutingComparisonOnGraph(t.str(), g, 0, 3, pkt0);
        runRoutingComparisonOnGraph(t.str(), g, 0, 3, pkt1);
    }

    // Tinh huong 1B: Mang mau, dung kich ban data/scenarios/congestion.txt (Edge #2 R1-R3)
    std::cout << "--- Tinh huong 1B: Mang mau, kich ban congestion.txt (Edge #2 R1-R3) ---\n";
    Scenario congScen;
    IOManager::loadScenario("data/scenarios/congestion.txt", congScen);
    for (const auto& ev : congScen.events) {
        Graph g = backupGraph;
        Simulator::applyEvent(g, ev);
        std::ostringstream t;
        t << "t=" << std::fixed << std::setprecision(1) << ev.time << "s, Edge#" << ev.targetId
          << " load=" << std::setprecision(0) << (ev.value * 100.0) << "%";
        runRoutingComparisonOnGraph(t.str(), g, 0, 3, pkt0);
        runRoutingComparisonOnGraph(t.str(), g, 0, 3, pkt1);
    }

    // Tinh huong 1C: Mang mo rong (100 nut, 500 canh), MST + 10 cap du phong
    std::cout << "--- Tinh huong 1C: Mang mo rong (100 nut, 500 canh), MST + 10 cap du phong (0 -> 99) ---\n";
    {
        Graph g100 = generateValidNetworkGraph(100, 500, 20261130);
        MSTResult mst100 = buildMST(g100, costFn);
        selectBackupLinks(g100, mst100, 10, costFn);

        PathResult shortestLen = dijkstra(g100, 0, 99, lengthWeight, true);
        std::cout << "  Tuyen ngan nhat theo lengthWeight truoc khi gay nghen: "
                  << shortestLen.hopCount << " hops, dai "
                  << std::fixed << std::setprecision(0) << pathPhysicalLength(g100, shortestLen) << " m, canh=["
                  << formatEdgeIds(shortestLen.edges) << "]\n\n";

        Packet rtPkt = pkt0; rtPkt.source = 0; rtPkt.destination = 99;
        Packet bulkPkt = pkt1; bulkPkt.source = 0; bulkPkt.destination = 99;

        runRoutingComparisonOnGraph("100n - Trang thai nen", g100, 0, 99, rtPkt);
        runRoutingComparisonOnGraph("100n - Trang thai nen", g100, 0, 99, bulkPkt);

        // Gay nghen tren 2 canh giua tuyen ngan nhat (0.95 va 1.00)
        if (shortestLen.edges.size() >= 2) {
            Graph gCong = g100;
            size_t mid1 = shortestLen.edges.size() / 3;
            size_t mid2 = (2 * shortestLen.edges.size()) / 3;
            int eA = shortestLen.edges[mid1];
            int eB = shortestLen.edges[mid2];
            gCong.getEdge(eA).currentLoad = 0.95;
            gCong.getEdge(eB).currentLoad = 1.00;
            std::cout << "  Gay nghen cuc bo: Edge #" << eA << " (load=95%), Edge #" << eB << " (load=100%)\n\n";
            runRoutingComparisonOnGraph("100n - Nghen 95%/100%", gCong, 0, 99, rtPkt);
            runRoutingComparisonOnGraph("100n - Nghen 95%/100%", gCong, 0, 99, bulkPkt);
        }
    }

    std::cout << "====================================================================\n";
    std::cout << "  PHAN C: PHEP THU 2 - SO SANH CHIEN LUOC CHON CAP DU PHONG\n";
    std::cout << "====================================================================\n\n";

    runBackupComparison("Mang mau (6, 9)", rawGraph, costFn, {2});
    runBackupComparison("Mo rong 1 (100, 500)", generateValidNetworkGraph(100, 500, 20261130), costFn, {2, 5, 10, 20, 30}, true);
    runBackupComparison("Mo rong 2 (500, 2500)", generateValidNetworkGraph(500, 2500, 20261230), costFn, {10, 20}, true);

    return 0;
}
