#include "audio_output_device.hpp"

using namespace ps2sound;

struct Device {
    std::string calls;
    bool available=false;
    std::uint32_t open() {calls+='O';return available ? 42 : 0;}
    void flush() {calls+='F';}
    void resume(std::uint32_t id) {calls+=id==42 ? 'R' : '!';}
    void close(std::uint32_t id) {calls+=id==42 ? 'C' : '!';}
};

int main() {
    // Default, internal spaces, a BMP scalar and the maximum Unicode scalar.
    if(!valid_output_request("") || !valid_output_request("USB \xe9\x9f\xb3 \xf4\x8f\xbf\xbf"))return 1;
    const auto exact=std::string(1020,'x')+"\xf0\x9f\x8e\xa7";
    if(!valid_output_request(exact) || valid_output_request(exact+"x"))return 2;
    for(const auto name:{" USB","USB ","A\tB","\x7f","\x80","\xc0\x80","\xe0\x80\x80",
                         "\xed\xa0\x80","\xf0\x80\x80\x80","\xf4\x90\x80\x80","\xf0\x9f","\xe2(0"})
        if(valid_output_request(name))return 3;
    if(valid_output_request(std::string_view("a\0b",3)))return 4;

    OutputChoiceCache cache;
    unsigned scans=0;
    auto enumerate=[&](std::vector<std::string>& names) {
        names={"same","Z","same","A","","same"};
        return ++scans!=2;
    };
    cache.refresh(0,enumerate);
    cache.refresh(999,enumerate);
    if(scans!=1 || !cache.listed() || cache.choices()!=std::vector<std::string>{"","A","Z"})return 5;
    // A partial inventory cannot prove a device unique. Preserve only default.
    cache.refresh(1000,enumerate);
    cache.refresh(1200,enumerate);
    if(scans!=2 || cache.listed() || cache.choices()!=std::vector<std::string>{""})return 6;
    cache.invalidate();
    cache.refresh(1200,enumerate);
    cache.refresh(1201,enumerate,true);
    if(scans!=4 || !cache.listed())return 7;

    OutputDeviceRecovery output;
    Device device;
    if(output.start(0,device) || output.retry_due(1999) || !output.retry_due(2000))return 8;
    device.available=true;
    output.added(true,10);
    if(output.poll(250,device))return 9;
    output.added(false,260);
    if(!output.poll(260,device) || output.id()!=42 || device.calls!="OOFR")return 10;
    output.removed(42,true,270,device);
    output.removed(41,false,270,device);
    if(!output.id() || device.calls!="OOFR")return 11;
    output.removed(42,false,300,device);
    output.added(false,301);
    if(output.id() || output.poll(549,device) || device.calls!="OOFRCF")return 12;
    if(!output.poll(550,device) || output.id()!=42 || device.calls!="OOFRCFOFR")return 13;
    output.stop(device);
    output.added(false,560);
    if(output.id() || output.poll(5000,device) || device.calls!="OOFRCFOFRC")return 14;
    return 0;
}
