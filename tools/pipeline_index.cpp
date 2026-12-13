// Export only the pipeline features used for offline warmup ranking.
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unordered_set>
#include <vector>
#include <unordered_map>

#include "larp/gpu/pipeline_neighbors.h"
#include "larp/gpu/pipeline_parts.h"
#include "larp/gpu/pipeline_state.h"

int main(int argc, char** argv) {
  namespace pipe = larp::gpu::pipeline;
  if (argc == 3 && std::string_view(argv[2]) == "--siblings") {
    using pipe::make::Pending;
    const std::filesystem::path dir(argv[1]);
    std::ifstream drawn(dir / "drawn-pipelines.txt");
    std::unordered_set<std::string> keys;
    for (std::string key; drawn >> key;) keys.insert(key);
    if (!drawn.eof() || keys.empty()) return 4;
    std::vector<std::shared_ptr<Pending>> rows;
    pipe::neighbors::MeshAlternates plan;
    const auto read = pipe::created::read_listed(dir, [&](std::shared_ptr<Pending> p) {
      const auto& stages = p->shaders;
      if (p->graphics && stages.size() == 2 && stages[0]->stage == "mesh" && stages[1]->stage == "pixel") {
        plan.note(stages[0]->hash, stages[1]->hash, p->graphics.get(), rows.size(), keys.contains(p->key()));
        rows.push_back(p);
      }
      return p;
    });
    if (!read || read->without_shader) return 5;
    for (const auto choice : plan.select()) {
      Pending predicted(rows[choice.shaders]->shaders, rows[choice.graphics]->graphics);
      std::cout << predicted.key() << ' ' << rows[choice.shaders]->key() << ' ' << rows[choice.graphics]->key() << '\n';
    }
    return std::cout.flush() ? 0 : 3;
  }
  if (argc != 2) return 1;
  const auto input = pipe::detail::read_file(std::filesystem::path(argv[1]) / "created-pipelines.bin");
  if (!input || input->empty()) return 2;
  pipe::created::GraphicsStates states;
  std::unordered_map<const pipe::GraphicsState*, std::size_t> ids;
  const auto whole = pipe::created::visit_listed(*input, [&](const pipe::created::Listed& record) {
    const auto [state, description] = record.graphics_cached(states);
    if (!state || record.shaders.empty()) return;
    const auto id = ids.try_emplace(state.get(), ids.size()).first->second;
    std::cout << record.key_with(description) << ' ' << state->takes_quad_mask() << ' ' << std::dec << id;
    for (const auto& [stage, hash] : record.shaders) std::cout << ' ' << stage << '=' << std::hex << hash;
    std::cout << '\n';
  });
  return whole == input->size() && std::cout.flush() ? 0 : 3;
}
