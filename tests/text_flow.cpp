#include "ps2/text_flow.hpp"
#include "ps2/text_flow_ru.hpp"
#include <cstdio>
#include <stdexcept>

namespace {
using namespace ps2::text_flow;
using Bytes=std::vector<std::uint8_t>;
using Metrics=std::vector<std::uint32_t>;
constexpr std::uint8_t lf[]={'\n'};
constexpr Format format{lf,5,12,16,64};

void check(bool ok,const char *why) {
    if(!ok)throw std::runtime_error(why);
}

std::vector<Token> letters(std::u32string_view text) {
    std::vector<Token> tokens;
    for(auto ch:text)tokens.push_back(glyph(unsigned(tokens.size()),1,ch,1,ch==U' '?0:1));
    return tokens;
}

void measured_stream() {
    // Alternate wire format: a three-byte line separator, variable-length
    // glyphs and an embedded opaque command. Only the first break is new.
    constexpr std::uint8_t separator[]={'<','/','>'};
    const Format wire{separator,3,2,4,15};
    const Bytes source{'x',' ','@','7',0xc3,0xa9,'<','/','>','z',0};
    std::vector<Token> tokens{glyph(0,1,U'x',3,4),glyph(1,1,U' ',2,0),{2,2},
                              glyph(4,2,U'é',4,4),{6,3,0,0,0,0,false,false,true},glyph(9,1,U'z',1,1)};
    Layout out;
    check(plan(wire,source,tokens,4,out,Wrap::greedy,3)==Error::none,"measured run refused");
    const Bytes expected{'x',' ','<','/','>','@','7',0xc3,0xa9,'<','/','>','z',0};
    check(out.bytes==expected && out.lines==3 && out.offsets==Metrics{0,1,7,12} &&
          out.advances==Metrics{3,0,4,1},"wire/metric alignment or blank trimming");
    auto reject=[&](Format f,Error why) {
        check(plan(f,source,tokens,4,out,Wrap::greedy,3)==why,"wrong refusal");
        check(out.bytes==expected && out.lines==3 && out.offsets==Metrics{0,1,7,12},"partial publication");
    };
    auto short_buffer=wire;
    short_buffer.max_bytes=unsigned(expected.size()-1);
    reject(short_buffer,Error::bytes);
    auto few_slots=wire;
    few_slots.max_operations=3;
    reject(few_slots,Error::glyphs);
    auto wrong_break=wire;
    wrong_break.newline=lf;
    reject(wrong_break,Error::input);
    constexpr std::uint8_t embedded_nul[]={'!',0};
    wrong_break.newline=embedded_nul;
    reject(wrong_break,Error::input);
    tokens[0].ink=5;
    reject(wire,Error::width);
    tokens[1].offset=0;
    reject(wire,Error::input);
}

void boundaries() {
    Layout out;
    const Bytes label{'a',' ','b',0};
    auto group=letters(U"a b");
    group[1].join_space=true;
    check(plan(format,label,group,1,out,Wrap::readable,2)==Error::width,"hard join split");
    check(plan(format,label,group,1,out,Wrap::readable_flexible,2)==Error::none &&
          out.semantic_breaks==1 && out.bytes==Bytes{'a',' ','\n','b',0},"relaxed join");
    const Bytes word{'x','y','!',0};
    const auto run=letters(U"xy!");
    check(plan(format,word,run,2,out,Wrap::dialogue,2)==Error::width,"dialogue split a word");
    check(plan(format,word,run,2,out,Wrap::greedy,2)==Error::none && out.split_word &&
          out.bytes==Bytes{'x','\n','y','!',0},"orphan closing punctuation");
    const Bytes body{'a',' ','b',' ','c','\n',0};
    auto prose=letters(U"a b c");
    prose[1].prose_break=ProseBreak::sentence;
    prose.push_back({5,1,0,0,0,0,false,false,true});
    check(plan(format,body,prose,3,out,Wrap::dialogue_prose,3)==Error::none &&
          out.lines==3 && out.prose_authored_rows==2 && out.advances==Metrics{1,0,1,1,1} &&
          out.bytes==Bytes{'a',' ','\n','b',' ','c','\n',0},"sentence preference or terminal empty row");
    check(plan(format,body,prose,3,out,Wrap::dialogue_prose,5)==Error::lines,"invented dialogue rows");
    auto picture=letters(U"x *!");
    picture[2]={2,1,2,2,2};
    picture[2].inline_object=true;
    const Bytes prompt{'x',' ','*','!',0};
    check(plan(format,prompt,picture,3,out,Wrap::readable,2)==Error::none &&
          out.offsets==Metrics{0,1,4},"object consumed a glyph or lost its suffix");
    auto narrow=format;
    narrow.max_columns=2;
    check(plan(narrow,prompt,picture,3,out,Wrap::readable,2)==Error::width,"ignored object columns");
}

void authored_rows() {
    Format tall{lf,32,1,1,32};
    Bytes breaks;
    std::vector<Token> tokens;
    for(unsigned i=0;i<31;++i) {
        breaks.push_back('\n');
        tokens.push_back({i,1,0,0,0,0,false,false,true});
    }
    breaks.push_back(0);
    Layout out;
    check(plan(tall,breaks,tokens,1,out,Wrap::dialogue_prose,32)==Error::none &&
          out.bytes==breaks && out.lines==32 && out.prose_authored_rows==0x7fffffffu,"authored row mask");
    tall.max_lines=33;
    check(plan(tall,breaks,tokens,1,out,Wrap::dialogue_prose,33)==Error::input,"row mask overflow");
}

void typography() {
    constexpr std::u32string_view line=U"В лес! …Ёж";
    auto tokens=letters(line);
    ru::mark_dialogue_prose(tokens,[&](unsigned at){return line[at];});
    check(tokens[0].link && tokens[6].prose_break==ProseBreak::sentence && tokens[7].glue_right,
          "Russian link, sentence or leading pause");
    constexpr RoleScale<3> styles{{100,80,60},75};
    check(styles.common_width(20,[](unsigned cell){return cell>16?2u:cell>12?3u:4u;})==16,
          "family coverage threshold");
    Fit fit;
    const auto measure=[](unsigned cell,Layout &out){out.lines=2;return cell<=16?Error::none:Error::width;};
    check(styles.fit_static_panel({64,44,20,20,2},measure,16,fit) && fit.cell_x==16 &&
          fit.cell_y==16 && fit.gap==6,"compact style moved the baseline");
    check(!styles.fit_static_panel({64,43,20,20,2},measure,12,fit) && fit.cell_x==16,"lost row pitch");
    const Bytes label{'a',' ','b','b','b',0};
    const Bytes dots{0xe2,0x80,0xa6};
    Layout out;
    check(description_excerpt(format,label,letters(U"a bbb"),2,1,dots,glyph(0,3,U'…',1,1),out) &&
          out.bytes==Bytes{'a',0xe2,0x80,0xa6,0} && out.offsets==Metrics{0,1},"multibyte excerpt marker");
}
} // namespace

int main() {
    try {
        measured_stream();
        boundaries();
        authored_rows();
        typography();
    } catch(const std::exception &error) {
        std::fprintf(stderr,"text flow: %s\n",error.what());
        return 1;
    }
}
