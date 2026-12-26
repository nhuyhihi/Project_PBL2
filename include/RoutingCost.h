#ifndef ROUTING_COST_H
#define ROUTING_COST_H

#include "Edge.h"
#include "Node.h"
#include "Packet.h"
#include "Dijkstra.h"   // for HopWeightFn

// Tính chi phí định tuyến động theo QoS và trạng thái mạng
namespace RoutingCost {

// Hệ số phạt bậc thang theo tải trọng hiện tại của cạnh
double congestionPenalty(double load);

// Tính chi phí định tuyến một chặng (cạnh và nút nhận) cho gói tin (trả Config::INF nếu đứt hoặc vi phạm DF)
double calculateRoutingCost(const Packet& packet, const Edge& edge, const Node& nextNode);

// Đóng gói hàm chi phí định tuyến theo chặng cho Dijkstra
HopWeightFn makeHopWeightFn(const Packet& packet);

} // namespace RoutingCost

#endif // ROUTING_COST_H
