#include "dependency.hpp"
#include "terms.hpp"
#include <udpipe.h>
#include <memory>

using namespace std;
using namespace ufal::udpipe;

namespace yoneda {
class Parser final : public DependencyParser {
    unique_ptr<model> grammar;
    unique_ptr<input_format> tokenizer;
    unique_ptr<output_format> writer{output_format::new_output_format("conllu")};

  public:
    explicit Parser(const char *path) : grammar(model::load(path)),
                                       tokenizer(grammar ? grammar->new_tokenizer("") : nullptr) {
        if (!tokenizer || !writer)
            throw runtime_error(string("Cannot initialize UDPipe with ") + path);
    }

    vector<Relation> parse(const string &text, ostream &conllu) override {
        vector<Relation> result;
        tokenizer->set_text(text);
        sentence s;
        string error;
        while (tokenizer->next_sentence(s, error)) {
            if (!grammar->tag(s, "", error) || !grammar->parse(s, "", error))
                throw runtime_error("UDPipe: " + error);
            writer->write_sentence(s, conllu);
            for (auto &d : s.words) {
                if (d.head <= 0 || d.deprel == "punct" || d.deprel == "det" || d.deprel == "aux" ||
                    d.deprel == "case" || d.deprel == "cc" || d.deprel == "mark" || d.deprel == "cop")
                    continue;
                auto &h = s.words.at(d.head);
                auto dep = words(d.form), head = words(h.form);
                if (dep.size() != 1 || head.size() != 1)
                    continue;
                string rel = d.deprel;
                for (int child : d.children)
                    if (s.words[child].deprel == "case")
                        rel += ":" + s.words[child].lemma;
                result.push_back({dep[0], ":" + d.upostag + ">" + rel + ">" + h.upostag, head[0]});
                result.push_back({head[0], ":" + h.upostag + "<" + rel + "<" + d.upostag, dep[0]});
            }
        }
        if (!error.empty())
            throw runtime_error("UDPipe: " + error);
        return result;
    }
};
} // namespace yoneda

extern "C" yoneda::DependencyParser *yoneda_parser_v1(const char *path) {
    return new yoneda::Parser(path);
}
