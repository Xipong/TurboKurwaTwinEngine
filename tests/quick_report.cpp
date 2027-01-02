#include "quick_report.hpp"
#include <functional>
#include <vector>

using namespace ps2::quick;
using namespace std::chrono_literals;

int main() {
    const std::chrono::steady_clock::time_point start{};
    ReportFrames frames(start);
    if (frames.sample(start).fps != 0) return 1;
    for (int i=0; i<1200; ++i) frames.note(start + 20ms*i);
    const auto normal = frames.sample(start + 24s);
    if (normal.fps != 49.8 || normal.age != 0.02) return 2;  // 5 s boundary excluded
    const auto stalled = frames.sample(start + 30s);
    if (stalled.fps != 0 || stalled.age != 6.02) return 3;
    struct Options {
        bool pal = true;
        std::string command_line, memcard_path;
        std::function<std::string(std::size_t)> first_log = [](std::size_t) {
            return "[audio] selected output USB\n[other] ignored\n[audio] default output connected\n[pad] connected\n";
        };
    };
    const auto text = report_info(frames,Options{},"program:","demo",3000,true,"reports",true,false,
                                  {0,{},"unavailable"});
    for(const char *line: {"1 min 0 s of game time","unavailable","did not answer F9",
                           "[audio] selected output USB","[audio] default output connected","[pad] connected"})
        if(text.find(line)==std::string::npos) return 4;
    if(text.find("ignored")!=std::string::npos) return 5;
    if(frame_text(12345678)!="f12345678" || with_suffix("save.state",".ps2")!="save.state.ps2") return 6;
    std::vector<std::uint8_t> bytes;
    const auto file = std::filesystem::path(__FILE__);
    if(!read_whole(file,bytes,32) || bytes.size()!=std::filesystem::file_size(file) ||
       bytes.capacity()<bytes.size()+32 || read_whole(file,bytes,bytes.max_size())) return 7;
    using ps2::FileRead;
    const auto n = bytes.size();
    std::string text_bytes = "unchanged";
    if (ps2::read_file_bytes(file, text_bytes, {1, n - 1}) != FileRead::bounds ||
        ps2::read_file_bytes(file, text_bytes, {n + 1, n + 1}) != FileRead::bounds ||
        text_bytes != "unchanged") return 8;
    if (ps2::read_file_bytes(file, text_bytes, {n, n}) != FileRead::ok ||
        text_bytes != std::string(bytes.begin(), bytes.end())) return 9;
    std::vector<std::uint8_t> copy(n);
    if (ps2::read_file_bytes(file, std::span(copy).first(n - 1)) != FileRead::bounds ||
        ps2::read_file_bytes(file, std::span(copy)) != FileRead::ok || copy != bytes) return 10;
}
