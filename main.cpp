/* Process Mapping Analyzer.
   Copyright (C) 2024  Henning Woydt

   This program is free software: you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation, either version 3 of the License, or any
   later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program.  If not, see <https://www.gnu.org/licenses/>.
==============================================================================*/
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>
#include <omp.h>

#include "src/definitions.h"
#include "src/graph.h"
#include "src/partition_util.h"

using namespace ProMapAnalyzer;

namespace {
    // Analyzes one partition of an already loaded graph and writes the JSON file.
    // Returns false (and writes nothing) if the inputs are invalid.
    // io_seconds is reported as "io_in"; graph_io_seconds (>= 0) is additionally
    // reported as "graph_io_in" (used in batch mode, where the graph read is shared).
    bool analyze_partition(const Graph &g,
                           const std::string &partition_path,
                           const std::string &hierarchy_str,
                           const std::string &distance_str,
                           const f64 epsilon,
                           const std::string &out_path,
                           const f64 io_base_seconds,
                           const f64 graph_io_seconds) {
        auto sp_io = std::chrono::system_clock::now();
        if (!file_exists(partition_path)) {
            std::cerr << "Partition file " << partition_path << " does not exist!" << std::endl;
            return false;
        }
        std::vector<u64> partition = read_partition(partition_path, g.n);
        std::vector<u64> hierarchy = convert<u64>(split(hierarchy_str, ':'));
        std::vector<u64> distance = convert<u64>(split(distance_str, ':'));
        u64 k = prod<u64>(hierarchy);
        auto ep_io = std::chrono::system_clock::now();

        if (g.n != partition.size()) {
            std::cerr << "Graph (n=" << g.n << ") and partition (n=" << partition.size() << ") do not have same number of vertices!" << std::endl;
            return false;
        }
        if (hierarchy.empty()) {
            std::cerr << "Entered hierarchy ('" << hierarchy_str << "') is not a valid hierarchy!" << std::endl;
            return false;
        }
        if (hierarchy.size() != distance.size()) {
            std::cerr << "Hierarchy size (" << hierarchy.size() << ") is not equal to Distance size (" << distance.size() << ")!" << std::endl;
            return false;
        }
        if (max(partition) >= k) {
            std::cerr << "Partition contains id " << max(partition) << " which is greater than k=" << k << std::endl;
            return false;
        }

        auto sp_process = std::chrono::system_clock::now();
    std::vector<f64> partition_balance = determine_partition_balance(g, partition, k);
    std::vector<u64> partition_weights = determine_partition_weights(g, partition, k);

    u64 edge_cut, weighted_edge_cut, comm_cost;
    std::vector<u64> edge_cut_layer, weighted_edge_cut_layer, comm_cost_layer;
    determine_all_stats(g, partition, hierarchy, distance, k, edge_cut, weighted_edge_cut, comm_cost, edge_cut_layer, weighted_edge_cut_layer, comm_cost_layer);

    std::vector<LinkStats> link_layer;
    LinkStats link_all;
    determine_link_stats(g, partition, hierarchy, link_layer, link_all);

    auto ep_process = std::chrono::system_clock::now();
    f64 duration_io = io_base_seconds + (f64) std::chrono::duration_cast<std::chrono::nanoseconds>(ep_io - sp_io).count() / 1e9;
    f64 duration_process = (f64) std::chrono::duration_cast<std::chrono::nanoseconds>(ep_process - sp_process).count() / 1e9;

    std::stringstream ss;
    ss << "{\n";

    ss << "\t\"n\": " << g.n << " ,\n";
    ss << "\t\"m\": " << g.m / 2 << " ,\n";
    ss << "\t\"graph_weight\": " << g.vertex_weights << " ,\n";
    ss << "\t\"edge_weight\": " << sum<weight_t>(g.edges_w) << " ,\n";
    ss << "\t\"edge_cut\": " << edge_cut << " ,\n";
    ss << "\t\"edge_cut_per_layer\": " << vectorToString(edge_cut_layer) << " ,\n";
    ss << "\t\"weighted_edge_cut\": " << weighted_edge_cut << " ,\n";
    ss << "\t\"weighted_edge_cut_per_layer\": " << vectorToString(weighted_edge_cut_layer) << " ,\n";
    ss << "\t\"comm_cost\": " << comm_cost << " ,\n";
    ss << "\t\"comm_cost_per_layer\": " << vectorToString(comm_cost_layer) << " ,\n";
    const u64 max_balance_pe = std::max_element(partition_balance.begin(), partition_balance.end()) - partition_balance.begin();
    const u64 min_balance_pe = std::min_element(partition_balance.begin(), partition_balance.end()) - partition_balance.begin();
    const f64 avg_balance = sum<double>(partition_balance) / static_cast<double>(k);
    f64 var_balance = 0.0;
    for (const f64 b: partition_balance) {
        var_balance += (b - avg_balance) * (b - avg_balance);
    }
    var_balance /= static_cast<f64>(k);

    auto link_json = [](const LinkStats &s) {
        std::ostringstream o;
        o << "{\"num_links\": " << s.num_links
          << ", \"min_link\": " << s.min_v << ", \"min_pair_link\": [" << s.min_a << ", " << s.min_b << "]"
          << ", \"min_layer_link\": " << s.min_layer
          << ", \"max_link\": " << s.max_v << ", \"max_pair_link\": [" << s.max_a << ", " << s.max_b << "]"
          << ", \"max_layer_link\": " << s.max_layer
          << ", \"avg_link\": " << s.avg << ", \"var_link\": " << s.var
          << ", \"std_link\": " << std::sqrt(s.var)
          << ", \"cv_link\": " << (s.avg > 0 ? std::sqrt(s.var) / s.avg : 0.0) << "}";
        return o.str();
    };
    ss << "\t\"link_messages\": " << link_json(link_all) << " ,\n";
    ss << "\t\"link_messages_per_layer\": [";
    for (size_t i = 0; i < link_layer.size(); ++i) {
        ss << (i ? ", " : "") << link_json(link_layer[i]);
    }
    ss << "] ,\n";

    ss << "\t\"max_balance\": " << max(partition_balance) << " ,\n";
    ss << "\t\"max_balance_pe\": " << max_balance_pe << " ,\n";
    ss << "\t\"avg_balance\": " << avg_balance << " ,\n";
    ss << "\t\"var_balance\": " << var_balance << " ,\n";
    ss << "\t\"std_balance\": " << std::sqrt(var_balance) << " ,\n";
    ss << "\t\"cv_balance\": " << (avg_balance > 0 ? std::sqrt(var_balance) / avg_balance : 0.0) << " ,\n";
    ss << "\t\"min_balance\": " << min(partition_balance) << " ,\n";
    ss << "\t\"min_balance_pe\": " << min_balance_pe << " ,\n";
    ss << "\t\"L_max\": " << ceil((1 + epsilon) * (static_cast<double>(g.vertex_weights) / static_cast<double>(k))) << ", \n";
    ss << "\t\"partition_balance\": " << vectorToString(partition_balance) << " ,\n";
    ss << "\t\"partition_weights\": " << vectorToString(partition_weights) << ", \n";
    ss << "\t\"is_balanced_on_epsilon\": " << (max(partition_balance) <= 1 + epsilon) << ", \n";
    ss << "\t\"is_balanced_on_L_max\": " << (static_cast<double>(max(partition_weights)) <= ceil((1 + epsilon) * (static_cast<double>(g.vertex_weights) / static_cast<double>(k)))) << ", \n";
    ss << "\t\"io_in\": " << duration_io << ", \n";
    if (graph_io_seconds >= 0.0) {
        ss << "\t\"graph_io_in\": " << graph_io_seconds << ", \n";
    }
    ss << "\t\"processed_in\": " << duration_process << "\n";

    ss << "}";

    std::ofstream out(out_path);
    out << ss.rdbuf();
    out.close();
    return true;

    }
}

int main(int argc, char *argv[]) {
    std::vector<std::string> args(argv, argv + argc);

    // Batch mode: read the graph once, analyze many partitions.
    if (argc >= 2 && args[1] == "--batch") {
        if (argc != 4 && argc != 5) {
            std::cerr << "Usage:\n  " << args[0] << " --batch <graph> <manifest> [threads]\n\n"
                      << "  <manifest> text file, one analysis per line:\n"
                      << "             <partition> <hierarchy> <distances> <epsilon> <output>\n"
                      << "  Entries with invalid input are skipped (no output file, message on stderr);\n"
                      << "  the exit code is 1 if any entry failed.\n";
            return EXIT_FAILURE;
        }
        const std::string graph_path = args[2];
        const std::string manifest_path = args[3];
        omp_set_num_threads(argc == 5 ? std::stoi(args[4]) : 1);

        std::ifstream manifest(manifest_path);
        if (!manifest.is_open()) {
            std::cerr << "Could not open manifest " << manifest_path << std::endl;
            return EXIT_FAILURE;
        }
        struct Entry { std::string part, hier, dist, out; f64 eps; };
        std::vector<Entry> entries;
        std::string line;
        while (std::getline(manifest, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream is(line);
            Entry e;
            if (!(is >> e.part >> e.hier >> e.dist >> e.eps >> e.out)) {
                std::cerr << "Malformed manifest line: " << line << std::endl;
                return EXIT_FAILURE;
            }
            entries.push_back(e);
        }

        auto sp_graph = std::chrono::system_clock::now();
        Graph g(graph_path);
        const f64 graph_io = (f64) std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now() - sp_graph).count() / 1e9;

        int n_failed = 0;
        for (const Entry &e: entries) {
            if (!analyze_partition(g, e.part, e.hier, e.dist, e.eps, e.out, 0.0, graph_io)) {
                ++n_failed;
            }
        }
        return n_failed == 0 ? 0 : 1;
    }

    // std::string graph_path     = "../data/graphs/eur.graph";
    // std::string partition_path = "../data/partitions/eur.txt";
    // std::string graph_path     = "../data/graphs/cop20k_A.mtx.graph";
    // std::string partition_path = "../data/partitions/a.txt";
    std::string graph_path = "../build/del24.graph";
    std::string partition_path = "../build/SharedMap_10_del24.txt";
    std::string hierarchy_str = "4:8:6";
    std::string distance_str = "1:10:100";
    f64 epsilon = 0.03;
    std::string out_path = "out.JSON";
    int threads = 1;

    if (argc == 7 || argc == 8) {
        graph_path = args[1];
        partition_path = args[2];
        hierarchy_str = args[3];
        distance_str = args[4];
        epsilon = std::stod(args[5]);
        out_path = args[6];
        if (argc == 8) {
            threads = std::stoi(args[7]);
        }
    } else {
        std::cerr
                << "Error: invalid number of arguments (" << argc - 1 << " given).\n\n"
                << "Usage:\n"
                << "  " << args[0]
                << " <graph> <partition> <hierarchy> <distances> <epsilon> <output> [threads]\n\n"
                << "Arguments:\n"
                << "  <graph>       Path to input graph file (METIS format)\n"
                << "  <partition>   Path to partition file\n"
                << "  <hierarchy>   Colon-separated hierarchy levels (e.g. 4:8:6)\n"
                << "  <distances>   Colon-separated distance thresholds (e.g. 1:10:100)\n"
                << "  <epsilon>     Approximation parameter (e.g. 0.03)\n"
                << "  <output>      Output JSON file\n"
                << "  [threads]     Number of threads (default: 1)\n\n"
                << "Example:\n"
                << "  " << args[0]
                << " graph.graph part.txt 4:8:6 1:10:100 0.03 out.json 4\n";

        std::exit(EXIT_FAILURE);
    }

    omp_set_num_threads(threads);

    auto sp_io = std::chrono::system_clock::now();
    Graph g(graph_path);
    const f64 graph_io = (f64) std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now() - sp_io).count() / 1e9;
    return analyze_partition(g, partition_path, hierarchy_str, distance_str, epsilon, out_path, graph_io, -1.0) ? 0 : EXIT_FAILURE;
}
