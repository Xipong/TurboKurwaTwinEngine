#pragma once
// Measured text layout over contiguous spans of a NUL-terminated byte stream.
// Adapters decode their wire format and supply glyph, control and object metrics.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace ps2::text_flow {
// The output includes its terminator. Explicit and inserted line breaks use
// the same nonempty, NUL-free sequence. The authored-row mask covers 32 rows.
struct Format {
    std::span<const std::uint8_t> newline;
    std::uint32_t max_lines{}, max_columns{}, max_operations{}, max_bytes{};
};

enum class ProseBreak : std::uint8_t { none, clause, sentence, discouraged };
struct Token {
    std::uint32_t offset{}, size{}, advance{}, ink{}, columns{}, operations{};
    bool metric{}, break_after{}, newline{};
    // Blank ink may lose its advance only at an automatic right-edge wrap;
    // its bytes, glyph operation and metric slot are still retained.
    bool space{}, glue_left{}, glue_right{}, decimal{};
    bool sentence_end{}, hyphen{}, join_space{}, link{};
    ProseBreak prose_break{};
    // Measured authored sprite: it has width/columns, but no ordinary glyph.
    bool inline_object{};
};

// A single proportional glyph. An adapter may augment the Unicode hints
// below with punctuation recognized only in its original encoding.
inline Token glyph(std::uint32_t offset,std::uint32_t size,char32_t scalar,
                   std::uint32_t advance,std::uint32_t ink) {
    const bool space=scalar==U' ';
    const bool close=std::u32string_view(U",.!?:;%)]}>»").find(scalar)!=std::u32string_view::npos;
    const bool open=std::u32string_view(U"([{<«").find(scalar)!=std::u32string_view::npos;
    const bool decimal=scalar>=U'0' && scalar<=U'9';
    const bool sentence=scalar==U'.' || scalar==U'!' || scalar==U'?';
    const bool hyphen=scalar==U'-' || scalar==U'‐';
    return {offset,size,advance,ink,1,1,true,space,false,space,close,open,decimal,sentence,hyphen};
}

struct Layout {
    std::vector<std::uint8_t> bytes;
    std::vector<std::uint32_t> offsets, advances;
    unsigned lines = 1, semantic_breaks = 0;
    bool split_word{}; // emergency cut inside an otherwise indivisible run
    unsigned prose_weak_breaks{}, prose_short_fragments{};
    std::uint32_t prose_authored_rows{};
};
// All dimensions are in the caller's common fixed-point units. Fitting
// cannot change the aperture, row pitch, source bytes or reveal operation
// count. Font size and line pitch belong to the widget's typography role,
// not the contents of an individual string.
struct Box { std::uint32_t width{},height{},cell_x{},cell_y{},gap{}; };
struct Fit { Layout layout; std::uint32_t cell_x{},cell_y{},gap{}; bool excerpt{}; };
enum class Error { none, input, width, lines, glyphs, bytes };
// Greedy permits emergency cuts; dialogue refuses them for caller-controlled
// fallback. Readable balances whole words, optionally relaxing joined blanks.
// Dialogue prose must fill exactly the given number of rows, not just fit it.
enum class Wrap { greedy, dialogue, readable, readable_flexible, dialogue_prose };
inline bool readable_wrap(Wrap wrap) noexcept {return wrap==Wrap::readable || wrap==Wrap::readable_flexible;}
inline bool visible(const Token &t) noexcept {return t.metric || t.advance || t.ink || t.columns;}

namespace detail {
// A readable line can end only at a word break, compound split, newline or EOF.
// Inline objects contribute their native column count, not a glyph slot.
inline bool word_break(std::span<const Token> tokens, std::size_t i, bool dialogue) {
    const auto &left=tokens[i-1];
    if(dialogue)while(i<tokens.size() && !tokens[i].newline && !visible(tokens[i]))++i;
    if(i==tokens.size())return false;
    const auto &right=tokens[i];
    if (right.newline || right.space) return false;
    if (left.space && left.break_after) return true;
    if(dialogue)return false; // do not invent prose compound-word breaks
    return left.hyphen && i>=2 && !tokens[i-2].space && !tokens[i-2].newline &&
           !tokens[i-2].decimal && !right.decimal;
}

struct ReadableLine {
    std::uint64_t pen{}, used{}, columns{};
    unsigned words{};
    bool blank=true, sentence=false;

    void extend(std::span<const Token> run) {
        for (const auto &t : run) {
            // Trailing blanks keep their bytes but do not widen the line.
            if (!visible(t))continue;
            columns+=t.columns;
            if (!t.space || t.ink) {
                if (blank) ++words;
                used=std::max(used,pen+std::max(t.ink,t.advance));
                if (t.sentence_end) sentence=true;
                else if (!t.glue_left) sentence=false;
            }
            pen+=t.advance;
            blank=t.space;
        }
    }
};

inline bool short_fragment(const ReadableLine &line,unsigned width,bool inner) {
    return line.words==1 && 2*line.used<width && inner;
}

// A tiny two-word continuation (for example a preposition and pronoun)
// is an orphan too. It must not be used to "fix" a one-word widow merely
// by moving it to a different row. This is only a bounded prose preference.
inline bool dialogue_short_fragment(const ReadableLine &line,unsigned width,bool inner) {
    return short_fragment(line,width,inner) ||
        (inner && line.words>0 && line.words<=2 && 3*line.used<width);
}

inline bool complete_dialogue_line(const ReadableLine &line,unsigned width,bool automatic,
                                   const Token *preceding) {
    return !automatic && preceding && line.sentence &&
           preceding->prose_break==ProseBreak::sentence && 5*line.used>=width;
}

inline constexpr unsigned row_capacity=std::numeric_limits<decltype(Layout::prose_authored_rows)>::digits;
struct ReadableBreaks {
    std::array<unsigned,row_capacity> after{};
    unsigned count{}, groups{};
};

// Only legal line starts need a row table. Each entry describes one suffix
// using exactly the requested number of rows. A terminal newline owns an empty row.
inline Error choose_breaks(const Format &format, std::span<const Token> tokens,
                           const std::vector<bool> &breakable,
                           unsigned width, unsigned limit, ReadableBreaks &out,bool dialogue) {
    struct Boundary {
        unsigned token;
        unsigned min_rows=~0u;
    };
    std::vector<Boundary> cuts;
    cuts.reserve(tokens.size()+1);
    cuts.push_back({0});
    unsigned glyphs=0;
    for (unsigned i=0;i<tokens.size();++i) {
        const auto &t=tokens[i];
        if (!t.newline) {
            // The dialogue adapter admits only known neutral controls here.
            // They occupy bytes, but not a glyph, column or reveal operation.
            if(t.inline_object) {
                // A source-authenticated image or font run owns its native width,
                // not an ordinary text operation. Its bytes and extent remain
                // indivisible when selecting a word boundary near the image.
                if(t.metric || t.operations || !t.advance || !t.ink || t.ink!=t.advance || t.space)
                    return Error::input;
            } else if(!(dialogue && !visible(t) && !t.operations)) {
                if (!t.metric || t.operations!=1 || t.columns!=1) return Error::input;
                if (++glyphs>format.max_operations) return Error::glyphs;
            }
        }
        if (t.newline || i+1==tokens.size() || (breakable[i+1] && word_break(tokens,i+1,dialogue)))
            cuts.push_back({i+1});
    }

    // Breaking a group is always worse than an uneven margin. On a tie
    // prefer the longer first line, including when comparing row counts.
    struct Choice {
        std::uint64_t cost=UINT64_MAX;
        unsigned groups=~0u, next{};
        bool better(const Choice &other) const {
            if (groups!=other.groups) return groups<other.groups;
            if (cost!=other.cost) return cost<other.cost;
            return next>other.next;
        }
    };
    const auto last=unsigned(cuts.size()-1);
    const bool bounded=!dialogue && limit<format.max_lines;
    const auto unit=std::uint64_t(width)*width;
    std::vector<Choice> best(cuts.size()*(limit+1));
    auto choice=[&](unsigned i, unsigned rows) -> Choice & {
        return best[i*(limit+1)+rows];
    };
    cuts[last].min_rows=tokens.empty() || tokens.back().newline ? 1u : 0u;
    choice(last,cuts[last].min_rows)={0,0,last};

    for (unsigned i=last;i-->0;) {
        ReadableLine line;
        for (unsigned j=i+1;j<=last;++j) {
            const auto after=cuts[j].token;
            const auto &edge=tokens[after-1];
            const auto end=after-unsigned(edge.newline);
            const auto begin=cuts[j-1].token;
            line.extend(tokens.subspan(begin,end-begin));
            if (line.used>width || line.columns>format.max_columns) break;
            const bool final=!edge.newline && j==last;
            const bool automatic=!edge.newline && !final;
            // Do not change the width of authored trailing spaces to make a
            // different break fit. The normal dialogue plan remains valid.
            if(dialogue && !automatic && line.pen>width)break;
            if (automatic && !line.words) continue;
            const auto tail=cuts[j].min_rows;
            if (tail!=~0u) {
                // Keep reachability past the card limit to distinguish
                // excess lines from a word that never fits at any height.
                cuts[i].min_rows=std::min(cuts[i].min_rows,tail+1);
                const auto slack=width-line.used;
                auto cost=slack*slack;
                // A short final reply can be a whole sentence, not the
                // orphan tail of the preceding one. Keep tiny fragments costly.
                const bool complete=dialogue &&
                    complete_dialogue_line(line,width,automatic,i ? &tokens[cuts[i].token-1] : nullptr);
                if(complete)cost=cost*3/4;
                if (automatic && !dialogue && !line.sentence) cost+=unit/4;
                if (automatic && dialogue) {
                    if(edge.prose_break==ProseBreak::discouraged)cost+=unit/2;
                    // A sentence boundary is useful where it fits, but not
                    // enough to pay for leaving a tiny island of text above it.
                    const bool substance=3*line.used>=width;
                    if(!substance || edge.prose_break!=ProseBreak::sentence)
                        cost+=substance && edge.prose_break==ProseBreak::clause ? unit/16 : unit/3;
                }
                if (automatic && edge.hyphen) cost+=unit/4;
                if (!complete && (dialogue?dialogue_short_fragment(line,width,i || !final):
                                            short_fragment(line,width,i || !final)))
                    cost+=unit/2;
                if (bounded) cost+=unit/16;
                const unsigned broken=automatic && edge.join_space;

                // Ordinary prose minimizes rows first. A bounded card may
                // prefer an extra row for a more coherent phrase layout.
                const auto stop=bounded || dialogue ? limit : std::min(limit,tail+1);
                for (auto k=tail;k<stop;++k) {
                    const auto &rest=choice(j,k);
                    if (rest.groups==~0u) continue;
                    const Choice candidate{cost+rest.cost,broken+rest.groups,j};
                    auto &current=choice(i,k+1);
                    if (candidate.better(current)) current=candidate;
                }
            }
            if (edge.newline) break;
        }
    }

    auto rows=cuts[0].min_rows;
    if (rows==~0u) return Error::width;
    if (rows>limit) return Error::lines;
    if(dialogue) {
        if(choice(0,limit).groups==~0u)return Error::lines;
        rows=limit; // the existing balloon owns its row count
    }
    if (bounded) {
        for (auto k=rows+1;k<=limit;++k)
            if (choice(0,k).better(choice(0,rows))) rows=k;
    }

    out.groups=choice(0,rows).groups;
    for (unsigned i=0;i<last;--rows) {
        i=choice(i,rows).next;
        out.after[out.count++]=cuts[i].token;
    }
    return Error::none;
}
} // namespace detail

// A failed plan leaves out unchanged. Every source byte (including controls and
// the final NUL) is retained, inserting only whole newlines at token boundaries.
// Metrics index the resulting immutable byte stream, not the input token list.
inline Error plan(const Format &format, std::span<const std::uint8_t> source,
                  std::span<const Token> tokens, std::uint32_t width, Layout &out,
                  Wrap wrap, unsigned line_limit) {
    if (!line_limit || line_limit>format.max_lines || format.max_lines>detail::row_capacity ||
        !width || width>65535 ||
        format.newline.empty() || std::find(format.newline.begin(),format.newline.end(),0)!=format.newline.end() ||
        source.empty() || source.size()>format.max_bytes ||
        source.back() || std::find(source.begin(), source.end()-1, 0) != source.end()-1)
        return Error::input;
    std::size_t consumed = 0;
    for (const auto &t : tokens) {
        if (!t.size || t.offset != consumed || t.size > source.size()-1-consumed)
            return Error::input;
        if(t.join_space && (!t.space || t.ink || t.newline || !t.metric))return Error::input;
        if (t.newline && (t.size != format.newline.size() ||
                         !std::equal(format.newline.begin(),format.newline.end(),source.begin()+t.offset) ||
                         t.advance || t.ink || t.columns || t.operations || t.metric || t.break_after ||
                         t.space || t.glue_left || t.glue_right))
            return Error::input;
        consumed += t.size;
    }
    if (consumed != source.size()-1) return Error::input;
    // Word separators and emergency splits must share the same glue rules.
    // Ordinary blanks and zero-width controls do not become punctuation's
    // owner: protect every boundary up to the next nonblank visible token.
    // An authored newline remains an explicit break, even beside glued punctuation.
    std::vector<bool> breakable(tokens.size()+1,true);
    std::size_t previous=tokens.size();
    bool joined=false;
    for(std::size_t i=0;i<tokens.size();++i) {
        const auto &t=tokens[i];
        if(t.newline){previous=tokens.size();joined=false;continue;}
        if(t.space){joined|=t.join_space;continue;}
        if(!visible(t))continue;
        if(previous!=tokens.size() && ((joined && wrap!=Wrap::readable_flexible) ||
            tokens[previous].glue_right || t.glue_left ||
            (wrap!=Wrap::greedy && (tokens[previous].link || (tokens[previous].decimal && t.decimal)))))
            std::fill(breakable.begin()+previous+1,breakable.begin()+i+1,false);
        previous=i;joined=false;
    }
    Layout next;
    std::uint64_t x = 0, columns = 0, total = 0;
    auto newline = [&]() {
        if (next.lines >= line_limit) return Error::lines;
        if (format.newline.size() >= format.max_bytes-next.bytes.size()) return Error::bytes;
        next.bytes.insert(next.bytes.end(),format.newline.begin(),format.newline.end());
        ++next.lines; x = 0; columns = 0;
        return Error::none;
    };
    struct Extent { std::uint64_t pen{}, right{}, columns{}; bool trim{}; };
    auto fits = [&](const Extent &e, std::uint64_t origin, std::uint64_t count) {
        return origin+std::max(e.pen,e.right) <= width && count+e.columns <= format.max_columns;
    };
    auto measure = [&](std::size_t first, std::size_t last, std::uint64_t origin) {
        Extent e;
        for (std::size_t i=first;i<last;++i) {
            const auto &t=tokens[i];
            e.right=std::max(e.right,e.pen+t.ink);
            // A blank at the right edge must not force an otherwise fitting
            // word onto another row or become a row of its own. Never drop ink.
            e.trim=i+1==last && t.space && !t.ink && origin+e.pen<=width && origin+e.pen+t.advance>width;
            e.pen+=e.trim?0:t.advance;e.columns+=t.columns;
        }
        return e;
    };
    auto append = [&](std::size_t first, std::size_t last, bool trim, bool trim_tail=false) {
        if (first==last) return Error::none;
        auto trim_at=last;
        if (trim_tail) {
            while (trim_at>first && tokens[trim_at-1].space && !tokens[trim_at-1].ink) --trim_at;
        }
        const auto begin=tokens[first].offset;
        const auto inserted=std::uint32_t(next.bytes.size())-begin;
        for (std::size_t i=first;i<last;++i) {
            const auto &t=tokens[i];
            if (total+t.operations>format.max_operations) return Error::glyphs;
            if (std::uint64_t(inserted)+t.offset+t.size>=format.max_bytes) return Error::bytes;
            const auto advance=i>=trim_at || (trim && i+1==last) ? 0u : t.advance;
            if (t.metric) {
                next.offsets.push_back(t.offset+inserted);
                next.advances.push_back(advance);
            }
            total+=t.operations;
            columns+=t.columns;
            x+=advance;
        }
        // The validated tokens cover a contiguous source range. Copy it once.
        const auto end=tokens[last-1].offset+tokens[last-1].size;
        next.bytes.insert(next.bytes.end(),source.begin()+begin,source.begin()+end);
        return Error::none;
    };
    const bool dialogue=wrap==Wrap::dialogue_prose;
    if (readable_wrap(wrap) || dialogue) {
        detail::ReadableBreaks breaks;
        const auto result=detail::choose_breaks(format,tokens,breakable,width,line_limit,breaks,dialogue);
        if (result!=Error::none) return result;
        next.semantic_breaks=breaks.groups;
        next.offsets.reserve(tokens.size());
        next.advances.reserve(tokens.size());
        const auto room=format.max_bytes-source.size();
        next.bytes.reserve(source.size()+std::min(room,format.newline.size()*breaks.count));
        std::size_t first=0;
        for (unsigned row=0;row<breaks.count;++row) {
            const auto after=breaks.after[row];
            const bool authored=tokens[after-1].newline;
            const bool automatic=!authored && after<tokens.size();
            const auto end=after-unsigned(authored);
            if(dialogue) {
                if(authored)next.prose_authored_rows|=1u<<row;
                detail::ReadableLine line;
                line.extend(tokens.subspan(first,end-first));
                next.prose_weak_breaks+=automatic && tokens[end-1].prose_break==ProseBreak::discouraged;
                next.prose_short_fragments+=detail::dialogue_short_fragment(line,width,first || authored || automatic) &&
                    !detail::complete_dialogue_line(line,width,automatic,first ? &tokens[first-1] : nullptr);
            }
            // The solver measures visible automatic rows without trailing
            // word separators. Publish that same extent to the text body
            // and ink renderer; a fitting but invisible separator cannot
            // widen the centered balloon. Explicit breaks and final rows keep
            // their explicitly authored spaces and every reveal operation.
            const bool trim_tail=!dialogue || automatic;
            const auto error=append(first,end,false,trim_tail);
            if (error!=Error::none) return error;
            if (authored || after<tokens.size()) {
                const auto e=newline();
                if (e!=Error::none) return e;
            }
            first=after;
        }
        next.bytes.push_back(0);
        out=std::move(next);
        return Error::none;
    }
    auto flush = [&](std::size_t first, std::size_t last) {
        auto extent=measure(first,last,x);
        if (fits(extent,x,columns)) return append(first,last,extent.trim);
        if (x || columns) { const auto error=newline();if(error!=Error::none)return error; }
        extent=measure(first,last,0);
        if (fits(extent,0,0)) return append(first,last,extent.trim);
        // Retry dialogue without optional word links before splitting a
        // word. Punctuation and command boundaries stay hard on both passes.
        if (wrap==Wrap::dialogue) return Error::width;
        // A long translated word or unspaced Japanese run can use several
        // lines. Split only between complete visible tokens, keeping opening
        // and closing punctuation and compound controls on their owning side.
        while (first<last) {
            Extent part;std::size_t cut=first;const Token *previous=nullptr;
            bool split=false;
            for (std::size_t i=first;i<last;++i) {
                const auto &t=tokens[i];
                const bool is_visible=visible(t);
                if (is_visible && previous && breakable[i] && !previous->glue_right && !t.glue_left) cut=i;
                part.right=std::max(part.right,part.pen+t.ink);
                part.trim=i+1==last && t.space && !t.ink && part.pen<=width && part.pen+t.advance>width;
                part.pen+=part.trim?0:t.advance;part.columns+=t.columns;
                if (!fits(part,0,0)) {
                    if (cut==first) return Error::width;
                    next.split_word=true;
                    auto error=append(first,cut,false);if(error!=Error::none)return error;
                    error=newline();if(error!=Error::none)return error;
                    first=cut;split=true;break;
                }
                if (is_visible) previous=&t;
            }
            if (!split) return append(first,last,part.trim);
        }
        return Error::none;
    };
    std::size_t first = 0;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i].newline) {
            auto error = flush(first, i); if (error != Error::none) return error;
            error = newline(); if (error != Error::none) return error;
            first = i+1;
        } else if (tokens[i].break_after && breakable[i+1]) {
            const auto error = flush(first, i+1); if (error != Error::none) return error;
            first = i+1;
        }
    }
    const auto error = flush(first, tokens.size()); if (error != Error::none) return error;
    next.bytes.push_back(0);
    out = std::move(next);
    return Error::none;
}
// Scale the original glyph cell as a whole, retaining its aspect ratio
// and the authored row pitch. The surrounding card owns its width/height;
// a shorter glyph never makes the next row move toward it.
inline Box scale_role_cell(Box box,std::uint32_t cell_x) noexcept {
    if(!box.cell_x || !box.cell_y || !cell_x || cell_x>box.cell_x ||
       box.cell_x>65535 || box.cell_y>65535 ||
       std::uint64_t(box.cell_y)+box.gap>65535)return {};
    const auto cell_y=std::uint32_t((std::uint64_t(box.cell_y)*cell_x+box.cell_x/2)/box.cell_x);
    if(!cell_y)return {};
    box.gap+=box.cell_y-cell_y;
    box.cell_x=cell_x;box.cell_y=cell_y;
    return box;
}

// Explicitly opt-in for full-reveal static descriptions only. The source
// remains immutable; use the longest fitting complete word prefix and a
// visible ellipsis. Never hide malformed tokens or alter stateful controls.
inline bool description_excerpt(const Format &format, std::span<const std::uint8_t> source,
                                std::span<const Token> tokens,std::uint32_t width,
                                unsigned rows,std::span<const std::uint8_t> mark_bytes,
                                Token mark,Layout &out,Wrap wrap=Wrap::greedy) {
    if(!mark.size || mark_bytes.size()!=mark.size ||
       !mark.metric || mark.operations!=1 || mark.columns!=1 || mark.space ||
       mark.newline || !mark.advance || !mark.ink ||
       std::any_of(tokens.begin(),tokens.end(),[](const Token &t) {
           return !t.newline && (!t.metric || t.operations!=1 || t.columns!=1);
       }))return false;
    Layout complete;
    const auto error=plan(format,source,tokens,width,complete,wrap,rows);
    if(error==Error::none && complete.lines<=rows){out=std::move(complete);return true;}
    if(error==Error::input || error==Error::glyphs || error==Error::bytes)return false;
    for(auto end=tokens.size();end>1;) {
        --end;
        if(!tokens[end].space && !tokens[end].newline)continue;
        auto cut=end;
        while(cut && (tokens[cut-1].space || tokens[cut-1].newline))--cut;
        if(!cut || tokens[cut-1].glue_right || tokens[cut-1].link)continue;
        if(tokens[cut].space) {
            auto next=cut;
            while(next<tokens.size() && tokens[next].space)++next;
            if(std::any_of(tokens.begin()+cut,tokens.begin()+next,[](const auto &t){return t.join_space;}))continue;
            if(next<tokens.size() && ((tokens[cut-1].decimal && tokens[next].decimal) ||
                (readable_wrap(wrap) && tokens[next].glue_left)))continue;
        }
        const auto bytes=tokens[cut-1].offset+tokens[cut-1].size;
        if(bytes>=source.size() || mark_bytes.size()>=format.max_bytes-bytes)continue;
        std::vector<std::uint8_t> prefix(source.begin(),source.begin()+bytes);
        prefix.insert(prefix.end(),mark_bytes.begin(),mark_bytes.end());prefix.push_back(0);
        std::vector<Token> measured(tokens.begin(),tokens.begin()+cut);
        mark.offset=bytes;mark.glue_left=true;mark.break_after=false;
        measured.push_back(mark);
        Layout candidate;
        if(plan(format,prefix,measured,width,candidate,wrap,rows)==Error::none && candidate.lines<=rows) {
            out=std::move(candidate);return true;
        }
    }
    return false;
}

// The same authored font, baseline and pitch are used for every string in
// the role. Refuse an overflowing run instead of shrinking just that run.
template<class Measure>
bool fit_box(const Box &box,Measure measure,Fit &out) {
    const auto pitch=std::uint64_t(box.cell_y)+box.gap;
    if(!box.width || box.width>65535 || !box.height || box.height>65535 ||
       !box.cell_x || box.cell_x>65535 || !box.cell_y || pitch>65535 || pitch>box.height)
        return false;
    Layout candidate;
    if(measure(box.cell_x,candidate)!=Error::none ||
       std::uint64_t(candidate.lines)*pitch>box.height)return false;
    out={std::move(candidate),box.cell_x,box.cell_y,box.gap};
    return true;
}

// Ordered, discrete font styles for a family of labels. Choose the widest
// style covering the requested fraction of feasible labels, rounding up.
// A single overflowing label can try progressively narrower styles.
template<std::size_t N>
struct RoleScale {
    std::array<unsigned,N> percentages;
    unsigned coverage_percent;

    constexpr bool valid() const noexcept {
        return N && percentages.front()==100 && percentages.back()>0 &&
               std::is_sorted(percentages.rbegin(),percentages.rend()) &&
               coverage_percent>0 && coverage_percent<=100;
    }

    template<class Score>
    std::uint32_t common_width(std::uint32_t authored,Score score) const {
        if(!valid() || !authored || authored>65535)return 0;
        std::array<unsigned,N> cells{},coverage{};
        unsigned feasible=0;
        for(std::size_t i=0;i<N;++i) {
            cells[i]=(authored*percentages[i]+99u)/100u;
            coverage[i]=score(cells[i]);feasible=std::max(feasible,coverage[i]);
        }
        const auto common=(std::uint64_t(feasible)*coverage_percent+99u)/100u;
        for(std::size_t i=0;i<N;++i)if(coverage[i]>=common)return cells[i];
        return authored;
    }

    template<class Attempt>
    bool try_cells(std::uint32_t authored,std::uint32_t common,Attempt attempt) const {
        if(!valid() || !common || common>authored || authored>65535)return false;
        if(attempt(common))return true;
        auto previous=common;
        for(unsigned percent:percentages) {
            const auto cell=(authored*percent+99u)/100u;
            if(cell>=previous)continue;
            previous=cell;
            if(attempt(cell))return true;
        }
        return false;
    }

    // Only compact square fonts, preserving the original pitch. The authored
    // style is always attempted first, even if it is below the compact floor.
    template<class Measure>
    bool fit_static_panel(const Box &box,Measure measure,std::uint32_t min_cell,Fit &out) const {
        return try_cells(box.cell_x,box.cell_x,[&](std::uint32_t cell) {
            if(cell==box.cell_x)return fit_box(box,measure,out);
            return box.cell_x==box.cell_y && cell>=min_cell &&
                   fit_box(scale_role_cell(box,cell),measure,out);
        });
    }
};
} // namespace ps2::text_flow
