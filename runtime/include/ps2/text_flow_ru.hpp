#pragma once
// Optional Russian prose hints. Decode by source offset, not glyph index:
// encodings and embedded controls belong to the caller.
#include "ps2/text_flow.hpp"

namespace ps2::text_flow::ru {
// Keep common short constructions together when the balloon allows it.
// A closing comma or question mark belongs to the particle; punctuation
// after the first word, by contrast, may itself mark a clause boundary.
inline bool weak_phrase_boundary(std::u32string_view left,std::u32string_view right) {
    constexpr std::u32string_view separators=U",.!?:;…»";
    while(!right.empty() && separators.find(right.back())!=std::u32string_view::npos)
        right.remove_suffix(1);
    constexpr std::u32string_view prepositions[]={U"со",U"во",U"ко",U"обо",U"ото",
        U"изо",U"подо",U"из-за",U"из-под"};
    return right==U"бы" || right==U"же" || right==U"ли" || right==U"б" || right==U"ж" ||
        std::find(std::begin(prepositions),std::end(prepositions),left)!=std::end(prepositions) ||
        (right==U"что" && (left==U"так" || left==U"потому" || left==U"только")) ||
        (left==U"как" || left==U"что" || left==U"чтобы" || left==U"если" || left==U"когда") ||
        (left==U"так" && right==U"как") ||
        (left==U"то" && right==U"есть") || (left==U"всё" && right==U"равно");
}

// A short Russian linking word belongs to the next word. The decoder
// maps an already validated visible token's byte offset to its scalar.
template<class Decode>
void mark_russian_links(std::span<Token> tokens,Decode decode, bool dialogue_prose=false) {
    constexpr std::u32string_view links[]={U"а",U"и",U"в",U"к",U"с",U"у",U"о",
        U"на",U"за",U"по",U"до",U"от",U"из",U"об",U"не",U"ни",U"но",
        U"без",U"для",U"при",U"над",U"под",U"или"};
    // A phrase hint belongs to the separating blank, never to the glyph.
    // The row solver can still break it rather than lose a word or add a row.
    std::array<char32_t,6> previous{};
    unsigned previous_size=0;
    std::size_t tak_start{},tak_end{};
    for(std::size_t first=0;first<tokens.size();) {
        std::array<char32_t,6> word{};
        unsigned count=0;
        auto last=first, start=first;
        while(first<tokens.size() && !tokens[first].space && !tokens[first].newline) {
            const auto &t=tokens[first++];
            // Zero-width colour, wait and scale commands are not letters.
            if(!visible(t))continue;
            if(++count>(dialogue_prose ? word.size() : 3u))continue;
            auto ch=t.metric ? decode(t.offset) : char32_t{};
            if(ch>=U'А' && ch<=U'Я')ch+=U'а'-U'А';
            if(dialogue_prose && ch==U'Ё')ch=U'ё';
            word[count-1]=ch;
            last=first-1;
        }
        const std::u32string_view value(word.data(),count<=word.size()?count:0);
        if(first<tokens.size() && tokens[first].space && count && count<=3 &&
           std::find(std::begin(links),std::end(links),value)!=std::end(links))
            tokens[last].link=true;
        if(dialogue_prose) {
            if(count) {
                const std::u32string_view left(previous.data(),previous_size);
                if(start && tokens[start-1].space && weak_phrase_boundary(left,value))
                    tokens[start-1].prose_break=ProseBreak::discouraged;
                if(left==U"так" && value==U"и") {
                    tokens[tak_end].link=true; // keep the phrase "так и <verb>" together
                    if(tak_start && tokens[tak_start-1].space) {
                        auto prior=tak_start;
                        while(prior && !tokens[prior-1].newline &&
                              (tokens[prior-1].space || !visible(tokens[prior-1])))--prior;
                        if(prior && tokens[prior-1].metric && decode(tokens[prior-1].offset)==U',')
                            tokens[tak_start-1].prose_break=ProseBreak::clause;
                    }
                }
                previous=word;
                previous_size=unsigned(value.size());
                tak_start=start;tak_end=last;
            }
            if(first<tokens.size() && tokens[first].newline)previous_size=0;
        }
        ++first;
    }
}

// Mark a *preference*, not a forced sentence break. A lowercase continuation,
// abbreviated initials and decimals should not gain a preferred break.
template<class Decode>
void mark_dialogue_prose(std::span<Token> tokens,Decode decode) {
    mark_russian_links(tokens,decode,true);
    unsigned quotes=0;
    bool word_start=true;
    for(std::size_t i=0;i<tokens.size();++i) {
        auto &t=tokens[i];
        if(t.metric) {
            const auto ch=decode(t.offset);
            if(ch==U'«')++quotes;
            if(ch==U'»' && quotes)--quotes;
            if(ch==U'…') {
                // In "Что?! …Мне?!" the pause introduces the next word.
                // Skip neutral controls, but never a blank or explicit line break.
                auto next=i+1;
                while(next<tokens.size() && !tokens[next].newline && !visible(tokens[next]))++next;
                const auto letter=next<tokens.size() && tokens[next].metric ? decode(tokens[next].offset) : char32_t{};
                if(word_start && ((letter>=U'А' && letter<=U'я') || letter==U'Ё' || letter==U'ё'))
                    t.glue_right=true;
                else t.glue_left=t.sentence_end=true;
            }
        }
        if(t.newline || visible(t))word_start=t.newline || t.space;
        // A short quoted term is usually one semantic unit. Long quotations
        // may still wrap, and explicit line breaks remain authoritative.
        if(t.newline)quotes=0;
        if(quotes && t.space)t.prose_break=ProseBreak::discouraged;
    }
    for(std::size_t i=0;i<tokens.size();++i) {
        if(!tokens[i].space || tokens[i].prose_break==ProseBreak::discouraged)continue;
        auto next=i+1;
        while(next<tokens.size() && !tokens[next].newline &&
              (!visible(tokens[next]) || tokens[next].glue_right))++next;
        if(next==tokens.size() || !tokens[next].metric || tokens[next].space)continue;
        const auto first=decode(tokens[next].offset);
        if(first!=U'Ё' && (first<U'А' || first>U'Я'))continue;
        auto end=i;
        while(end && !tokens[end-1].newline) {
            const auto &last=tokens[end-1];
            if(!visible(last) || last.space ||
               (last.metric && std::u32string_view(U"’”»\"')]}").find(decode(last.offset))!=std::u32string_view::npos))--end;
            else break;
        }
        if(!end || !tokens[end-1].metric)continue;
        const auto mark=decode(tokens[end-1].offset);
        if(mark!=U'.' && mark!=U'!' && mark!=U'?' && mark!=U'…')continue;
        if(mark==U'.' && end>=2 && tokens[end-2].decimal)continue;
        if(mark==U'.' && end>=2 && tokens[end-2].metric) {
            const auto preceding=decode(tokens[end-2].offset);
            const bool initial=preceding==U'Ё' || (preceding>=U'А' && preceding<=U'Я');
            if(initial && (end==2 || tokens[end-3].space || tokens[end-3].newline))continue;
        }
        tokens[i].prose_break=ProseBreak::sentence;
    }
}
} // namespace ps2::text_flow::ru
