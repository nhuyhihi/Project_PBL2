#include <iostream>
#include <iomanip>
#include <sstream>
#include <vector>
#include <string>
#include <chrono>
#include <random>
#include <numeric>
#include <algorithm>
#include <set>
#include <cmath>

#include "Graph.h"
#include "DSU.h"
#include "Kruskal.h"
#include "Dijkstra.h"
#include "Connectivity.h"
#include "CostModel.h"
#include "RoutingCost.h"
#include "Validation.h"
#include "IOManager.h"

struct DatasetInfo {
    std::string name;
    int targetV;
    int targetE;
    Graph baseGraph;
    int actualV = 0;
    int actualE = 0;
    int feasibleE = 0;
    int srcNode = 0;
    int dstNode = 0;
};

// Tạo đồ thị mạng mở rộng có chủ đích:
// - Đảm bảo liên thông bằng cây khung cơ sở có độ sâu thực tế
// - Không có cạnh khuyên (u == v), không trùng cạnh
// - Đảm bảo totalPorts >= degree(u) cho mọi nút
// - Chiều dài cáp nằm trong giới hạn maxSegmentLength của từng loại cáp
Graph generateValidNetworkGraph(int numNodes, int numEdges, uint32_t seed) {
    std::mt19937 rng(seed);
    Graph g;

    // Khởi tạo tạm các nút (totalPorts sẽ được cập nhật theo bậc thực tế)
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

    // Bước 1: Tạo V - 1 cạnh cây khung liên thông (giới hạn khoảng cách chỉ số để đồ thị có nhiều chặng)
    const int window = std::max(5, numNodes / 15);
    for (int i = 1; i < numNodes; ++i) {
        int low = std::max(0, i - window);
        std::uniform_int_distribution<int> parentDist(low, i - 1);
        int p = parentDist(rng);
        addUniquePair(p, i);
    }

    // Bước 2: Sinh thêm các cạnh ngẫu nhiên cho đủ numEdges (tránh nối trực tiếp 0 và numNodes - 1)
    std::uniform_int_distribution<int> nodeDist(0, numNodes - 1);
    while (static_cast<int>(edgePairs.size()) < numEdges) {
        int u = nodeDist(rng);
        int v = nodeDist(rng);
        if ((u == 0 && v == numNodes - 1) || (u == numNodes - 1 && v == 0)) {
            continue;
        }
        addUniquePair(u, v);
    }

    // Đếm bậc của từng đỉnh để thiết lập totalPorts >= degree(u)
    std::vector<int> degree(numNodes, 0);
    for (const auto& pr : edgePairs) {
        degree[pr.first]++;
        degree[pr.second]++;
    }
    for (int i = 0; i < numNodes; ++i) {
        g.getNode(i).totalPorts = std::max(4, degree[i] + 2);
    }

    // Bước 3: Khởi tạo thông số vật lý hợp lệ cho từng cạnh
    std::uniform_real_distribution<double> fiberLenDist(100.0, 1600.0);
    std::uniform_real_distribution<double> copperLenDist(20.0, 90.0);
    std::uniform_real_distribution<double> terrainDist(1.0, 1.5);
    std::uniform_real_distribution<double> loadDist(0.10, 0.65);

    for (int id = 0; id < static_cast<int>(edgePairs.size()); ++id) {
        Edge e;
        e.id = id;
        e.u = edgePairs[id].first;
        e.v = edgePairs[id].second;

        // 80% cáp quang, 20% cáp đồng (đều thỏa mãn length <= maxSegmentLength)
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

struct Stats {
    double meanUs = 0.0;
    double medianUs = 0.0;
    double minUs = 0.0;
    double maxUs = 0.0;
};

Stats computeStats(std::vector<double> samples) {
    Stats s;
    if (samples.empty()) return s;
    std::sort(samples.begin(), samples.end());
    double sum = std::accumulate(samples.begin(), samples.end(), 0.0);
    s.meanUs = sum / static_cast<double>(samples.size());
    size_t n = samples.size();
    if (n % 2 == 1) {
        s.medianUs = samples[n / 2];
    } else {
        s.medianUs = 0.5 * (samples[n / 2 - 1] + samples[n / 2]);
    }
    s.minUs = samples.front();
    s.maxUs = samples.back();
    return s;
}

int main() {
    using Clock = std::chrono::steady_clock;

    CostModel costModel;
    if (!costModel.loadPricing("data/pricing.txt")) {
        std::cerr << "Khong the doc data/pricing.txt\n";
        return 1;
    }
    CostFn costFn = [&](const Edge& e) {
        return costModel.calculateCablingCost(e).total;
    };

    // Cấu hình gói tin chuẩn (tương đương Pkt #0 trong data/packets.txt)
    Packet pkt;
    pkt.id = 0;
    pkt.sizeBytes = 500;
    pkt.type = PacketType::REAL_TIME;
    pkt.protocol = Protocol::UDP;
    pkt.canFragment = false;
    pkt.newConnection = false;
    HopWeightFn weightFn = RoutingCost::makeHopWeightFn(pkt);

    std::vector<DatasetInfo> datasets;

    // 1. Mạng mẫu gốc từ tệp dữ liệu của đề tài (6 nút, 9 cạnh)
    {
        DatasetInfo d;
        d.name = "Mang mau (6, 9)";
        d.targetV = 6;
        d.targetE = 9;
        IOManager::loadNodes("data/nodes.txt", d.baseGraph);
        IOManager::loadEdges("data/edges.txt", d.baseGraph);
        d.actualV = d.baseGraph.V();
        d.actualE = d.baseGraph.E();
        for (int id : d.baseGraph.edgeIds()) {
            const Edge& e = d.baseGraph.getEdge(id);
            if (e.isUp && Validation::isStaticFeasible(e)) d.feasibleE++;
        }
        d.srcNode = 0; // R1
        d.dstNode = 3; // R4
        datasets.push_back(std::move(d));
    }

    // 2. Các bộ dữ liệu mở rộng
    const std::vector<std::pair<int, int>> scales = {
        {100, 500},
        {500, 2500},
        {1000, 5000}
    };
    uint32_t baseSeed = 20261130;
    for (size_t i = 0; i < scales.size(); ++i) {
        int V = scales[i].first;
        int E = scales[i].second;
        DatasetInfo d;
        d.name = "Mo rong " + std::to_string(i + 1) + " (" + std::to_string(V) + ", " + std::to_string(E) + ")";
        d.targetV = V;
        d.targetE = E;
        d.baseGraph = generateValidNetworkGraph(V, E, baseSeed + static_cast<uint32_t>(i) * 100);
        d.actualV = d.baseGraph.V();
        d.actualE = d.baseGraph.E();
        for (int id : d.baseGraph.edgeIds()) {
            const Edge& e = d.baseGraph.getEdge(id);
            if (e.isUp && Validation::isStaticFeasible(e)) d.feasibleE++;
        }
        d.srcNode = 0;
        d.dstNode = V - 1;
        datasets.push_back(std::move(d));
    }

    const int WARMUP_RUNS = 15;
    const int MEASURED_RUNS = 80;

    volatile size_t antiOptimizeSink = 0;

    struct SummaryRow {
        std::string dsName;
        int V = 0;
        int E_in = 0;
        int E_feas = 0;
        int mstEdges = 0;
        int candEdges = 0;
        int hops = 0;
        Stats mstStats;
        Stats backupStats;
        Stats dijkstraStats;
        Stats bfsStats;
    };
    std::vector<SummaryRow> summaryRows;

    std::cout << std::fixed << std::setprecision(2);
    std::cout << "========================================================================================\n";
    std::cout << "  KET QUA KHAO SAT THOI GIAN THUC THI THUAT TOAN (Don vi: micro-giay [us])\n";
    std::cout << "  Warmup: " << WARMUP_RUNS << " luot | Measured: " << MEASURED_RUNS << " luot\n";
    std::cout << "========================================================================================\n\n";

    for (auto& ds : datasets) {
        // Quyết định hệ số batch cho đồ thị nhỏ để giảm sai số độ phân giải đồng hồ
        const int batchSize = (ds.actualV <= 10) ? 200 : ((ds.actualV <= 100) ? 20 : 5);

        // Kiểm tra tính hợp lệ của kết quả thuật toán trên bộ dữ liệu trước khi đo
        Graph verifyGraph = ds.baseGraph;
        std::vector<Rejection> verifyRej;
        MSTResult mstVerify = buildMST(verifyGraph, costFn, &verifyRej);
        Graph postMstTemplate = verifyGraph; // Đồ thị ngay sau khi chạy buildMST (chưa chọn backup)

        BackupResult backupVerify = selectBackupLinks(verifyGraph, mstVerify, DEFAULT_BACKUP_LINKS, costFn);
        Graph postBackupTemplate = verifyGraph; // Đồ thị đã có MST + Backup (dùng cho Dijkstra và BFS)

        PathResult pathVerify = dijkstra(postBackupTemplate, ds.srcNode, ds.dstNode, weightFn, true);
        auto compsVerify = Connectivity::connectedComponents(postBackupTemplate, true);

        int candidatesCount = 0;
        for (int id : postMstTemplate.edgeIds()) {
            const Edge& e = postMstTemplate.getEdge(id);
            if (!e.isBuilt && e.isUp && Validation::isStaticFeasible(e)) candidatesCount++;
        }

        SummaryRow row;
        row.dsName = ds.name;
        row.V = ds.actualV;
        row.E_in = ds.actualE;
        row.E_feas = ds.feasibleE;
        row.mstEdges = static_cast<int>(mstVerify.edgeIds.size());
        row.candEdges = candidatesCount;
        row.hops = pathVerify.hopCount;

        std::cout << "----------------------------------------------------------------------------------------\n";
        std::cout << "Bo du lieu: " << ds.name
                  << " | V = " << ds.actualV
                  << ", E_input = " << ds.actualE
                  << ", E_feasible = " << ds.feasibleE << "\n";
        std::cout << "  + Kiem tra MST      : connected = " << (mstVerify.connected ? "TRUE" : "FALSE")
                  << ", so canh MST = " << mstVerify.edgeIds.size()
                  << ", bị loai = " << verifyRej.size()
                  << ", tong chi phi = " << mstVerify.totalCost << "\n";
        std::cout << "  + Kiem tra Backup   : E_cand = " << candidatesCount
                  << ", chon duoc = " << backupVerify.edgeIds.size() << "/" << DEFAULT_BACKUP_LINKS
                  << ", canh cay duoc bao ve = " << backupVerify.protectedTreeEdges << "/" << backupVerify.treeEdges << "\n";
        std::cout << "  + Kiem tra Dijkstra : reachable(" << ds.srcNode << " -> " << ds.dstNode << ") = "
                  << (pathVerify.reachable ? "TRUE" : "FALSE")
                  << ", so chang (hops) = " << pathVerify.hopCount
                  << ", totalCost = " << std::setprecision(6) << pathVerify.totalCost << std::setprecision(2) << "\n";
        std::cout << "  + Kiem tra BFS      : so thanh phan lien thong = " << compsVerify.size()
                  << " (kich thuoc TP1 = " << (compsVerify.empty() ? 0 : compsVerify[0].size()) << ")\n";
        std::cout << "  + Cau hinh do       : batchSize = " << batchSize << " lan goi / 1 luot do\n\n";

        // -----------------------------------------------------------------
        // 1. Đo hàm buildMST
        // -----------------------------------------------------------------
        {
            Graph work = ds.baseGraph;
            std::vector<Rejection> rej;
            for (int w = 0; w < WARMUP_RUNS; ++w) {
                MSTResult r = buildMST(work, costFn, &rej);
                antiOptimizeSink += r.edgeIds.size();
            }

            std::vector<double> samples;
            samples.reserve(MEASURED_RUNS);
            for (int m = 0; m < MEASURED_RUNS; ++m) {
                // buildMST gọi g.resetBuildState() và rejections->clear() ngay ở đầu hàm
                auto t0 = Clock::now();
                for (int b = 0; b < batchSize; ++b) {
                    MSTResult r = buildMST(work, costFn, &rej);
                    antiOptimizeSink += r.edgeIds.size();
                }
                auto t1 = Clock::now();
                double us = std::chrono::duration<double, std::micro>(t1 - t0).count() / batchSize;
                samples.push_back(us);
            }
            Stats st = computeStats(samples);
            row.mstStats = st;
            std::cout << "  [1] buildMST            : Mean = " << std::setw(8) << st.meanUs
                      << " us | Median = " << std::setw(8) << st.medianUs
                      << " us | Min = " << std::setw(8) << st.minUs
                      << " us | Max = " << std::setw(8) << st.maxUs << " us\n";
        }

        // -----------------------------------------------------------------
        // 2. Đo hàm selectBackupLinks
        // Chuẩn bị trước mảng batchSize bản sao của postMstTemplate ngoài đồng hồ đo
        // để mỗi lần gọi đều nhận đúng trạng thái ngay sau buildMST
        // -----------------------------------------------------------------
        {
            for (int w = 0; w < WARMUP_RUNS; ++w) {
                Graph gCopy = postMstTemplate;
                BackupResult br = selectBackupLinks(gCopy, mstVerify, DEFAULT_BACKUP_LINKS, costFn);
                antiOptimizeSink += br.edgeIds.size();
            }

            std::vector<double> samples;
            samples.reserve(MEASURED_RUNS);
            for (int m = 0; m < MEASURED_RUNS; ++m) {
                std::vector<Graph> batchGraphs(batchSize, postMstTemplate);
                auto t0 = Clock::now();
                for (int b = 0; b < batchSize; ++b) {
                    BackupResult br = selectBackupLinks(batchGraphs[b], mstVerify, DEFAULT_BACKUP_LINKS, costFn);
                    antiOptimizeSink += br.edgeIds.size();
                }
                auto t1 = Clock::now();
                double us = std::chrono::duration<double, std::micro>(t1 - t0).count() / batchSize;
                samples.push_back(us);
            }
            Stats st = computeStats(samples);
            row.backupStats = st;
            std::cout << "  [2] selectBackupLinks   : Mean = " << std::setw(8) << st.meanUs
                      << " us | Median = " << std::setw(8) << st.medianUs
                      << " us | Min = " << std::setw(8) << st.minUs
                      << " us | Max = " << std::setw(8) << st.maxUs << " us\n";
        }

        // -----------------------------------------------------------------
        // 3. Đo hàm dijkstra (trên hạ tầng đã lắp đặt onlyBuilt = true)
        // -----------------------------------------------------------------
        {
            for (int w = 0; w < WARMUP_RUNS; ++w) {
                PathResult pr = dijkstra(postBackupTemplate, ds.srcNode, ds.dstNode, weightFn, true);
                antiOptimizeSink += pr.nodes.size();
            }

            std::vector<double> samples;
            samples.reserve(MEASURED_RUNS);
            for (int m = 0; m < MEASURED_RUNS; ++m) {
                auto t0 = Clock::now();
                for (int b = 0; b < batchSize; ++b) {
                    PathResult pr = dijkstra(postBackupTemplate, ds.srcNode, ds.dstNode, weightFn, true);
                    antiOptimizeSink += pr.nodes.size();
                }
                auto t1 = Clock::now();
                double us = std::chrono::duration<double, std::micro>(t1 - t0).count() / batchSize;
                samples.push_back(us);
            }
            Stats st = computeStats(samples);
            row.dijkstraStats = st;
            std::cout << "  [3] dijkstra            : Mean = " << std::setw(8) << st.meanUs
                      << " us | Median = " << std::setw(8) << st.medianUs
                      << " us | Min = " << std::setw(8) << st.minUs
                      << " us | Max = " << std::setw(8) << st.maxUs << " us\n";
        }

        // -----------------------------------------------------------------
        // 4. Đo hàm connectedComponents (BFS kiểm tra liên thông trên hạ tầng đã lắp đặt)
        // -----------------------------------------------------------------
        {
            for (int w = 0; w < WARMUP_RUNS; ++w) {
                auto comps = Connectivity::connectedComponents(postBackupTemplate, true);
                antiOptimizeSink += comps.size();
            }

            std::vector<double> samples;
            samples.reserve(MEASURED_RUNS);
            for (int m = 0; m < MEASURED_RUNS; ++m) {
                auto t0 = Clock::now();
                for (int b = 0; b < batchSize; ++b) {
                    auto comps = Connectivity::connectedComponents(postBackupTemplate, true);
                    antiOptimizeSink += comps.size();
                }
                auto t1 = Clock::now();
                double us = std::chrono::duration<double, std::micro>(t1 - t0).count() / batchSize;
                samples.push_back(us);
            }
            Stats st = computeStats(samples);
            row.bfsStats = st;
            std::cout << "  [4] connectedComponents : Mean = " << std::setw(8) << st.meanUs
                      << " us | Median = " << std::setw(8) << st.medianUs
                      << " us | Min = " << std::setw(8) << st.minUs
                      << " us | Max = " << std::setw(8) << st.maxUs << " us\n\n";
        }

        summaryRows.push_back(row);
    }

    // In bảng tổng hợp theo Trung vị (Median) để số liệu ổn định tuyệt đối và dễ đưa vào báo cáo
    auto fmtCell = [](const Stats& s) {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(2) << s.medianUs << " us";
        return oss.str();
    };

    std::cout << "======================================================================================================\n";
    std::cout << "  BANG TONG HOP THOI GIAN THUC THI THUAT TOAN (Thoi gian trung vi [Median] - Don vi: micro-giay [us])\n";
    std::cout << "======================================================================================================\n";
    std::cout << std::left << std::setw(22) << "Thuat toan"
              << " | " << std::right << std::setw(16) << "6 nut, 9 canh"
              << " | " << std::right << std::setw(18) << "100 nut, 500 canh"
              << " | " << std::right << std::setw(19) << "500 nut, 2500 canh"
              << " | " << std::right << std::setw(20) << "1000 nut, 5000 canh" << "\n";
    std::cout << std::string(107, '-') << "\n";

    auto printAlgoRow = [&](const std::string& label, auto getter) {
        const int widths[4] = {16, 18, 19, 20};
        std::cout << std::left << std::setw(22) << label;
        for (size_t i = 0; i < summaryRows.size(); ++i) {
            std::cout << " | " << std::right << std::setw(widths[i]) << fmtCell(getter(summaryRows[i]));
        }
        std::cout << "\n";
    };

    printAlgoRow("buildMST",            [](const SummaryRow& r) { return r.mstStats; });
    printAlgoRow("selectBackupLinks",   [](const SummaryRow& r) { return r.backupStats; });
    printAlgoRow("dijkstra",            [](const SummaryRow& r) { return r.dijkstraStats; });
    printAlgoRow("connectedComponents", [](const SummaryRow& r) { return r.bfsStats; });
    std::cout << "======================================================================================================\n";

    if (antiOptimizeSink == 0) std::cout << "";
    return 0;
}
