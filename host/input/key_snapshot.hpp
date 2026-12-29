#pragma once

// The adapter validates platform paths and supplies the same-directory replacement.
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace keymap_file {
struct Snapshot {
    bool exists=false;
    std::string bytes;
    bool operator==(const Snapshot&) const = default;
};
inline Snapshot read(const fs::path &path) {
    validate_path(path);
    std::error_code error;
    const bool exists=fs::exists(path,error);
    require(!error,"cannot inspect keys.ini");
    if(!exists)return {};
    require(fs::is_regular_file(path),"keys.ini is not a regular file");
#ifdef _WIN32
    std::FILE *raw=::_wfopen(path.c_str(),L"rb");
#else
    std::FILE *raw=std::fopen(path.c_str(),"rb");
#endif
    require(raw!=nullptr,"cannot read keys.ini");
    const auto close=[](std::FILE *handle){std::fclose(handle);};
    std::unique_ptr<std::FILE,decltype(close)> file(raw,close);
    std::string bytes;char buffer[4096];
    for(;;){
        const auto count=std::fread(buffer,1,sizeof buffer,file.get());
        bytes.append(buffer,count);
        if(count<sizeof buffer)break;
    }
    const bool complete=std::ferror(file.get())==0;
    const bool closed=std::fclose(file.release())==0;
    require(complete&&closed,"cannot finish reading keys.ini");
    return {true,std::move(bytes)};
}
struct ExternalEdit : std::runtime_error {
    ExternalEdit() : std::runtime_error("keys.ini changed externally; retry the edit") {}
};

// Never truncate the original. Re-check the snapshot before replacing the
// file. Simultaneous writes by another process can still race the final move.
inline void commit(const fs::path &path,const Snapshot &expected,const std::string &bytes) {
    auto verify = [&] { if (read(path) != expected) throw ExternalEdit(); };
    verify();
    if (expected.exists && bytes == expected.bytes) return;
    replace_settings_file(path, bytes, verify);
}
inline void rewrite(const fs::path &path,const std::string &defaults,
                    const std::function<std::string(const std::string&)> &transform) {
    const auto expected=read(path);
    const auto bytes=transform(expected.exists?expected.bytes:defaults);
    commit(path,expected,bytes);
}
}
