// (longshot) A stage's DXIL, kept once however many stages have it: programs share stages (a fragment stage behind several
// vertex stages, one program's variants, its search's stages whose code is the table's), and each kept its own bytes for the run.
// SharedCode is a stage's hold on them: read as the vector it was, set as a whole (another stage's bytes never change under it).
// No Direct3D here: tests/test_d3d12_code.py runs it.
#pragma once

#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace d3d {

class CodeStore {
public:
    using Bytes = std::vector<uint8_t>;
    /// The kept bytes that are v's, or v itself, kept from now on until the last stage lets it go
    std::shared_ptr<const Bytes> keep(Bytes&& v) {
        if (v.empty()) return nullptr;
        const size_t h = std::hash<std::string_view>{}({reinterpret_cast<const char*>(v.data()), v.size()});
        std::lock_guard<std::mutex> g(mu_);
        for (auto [i, end] = kept_.equal_range(h); i != end;) {
            const std::shared_ptr<const Bytes> k = i->second.lock();
            if (!k) {
                i = kept_.erase(i);
                continue;
            }
            if (*k == v) return shared_ += v.size(), k;
            ++i;
        }
        if (kept_.size() >= sweep_) {   // (the ones nothing holds any more)
            std::erase_if(kept_, [](const auto& e) { return e.second.expired(); });
            sweep_ = kept_.size() * 2 + 1024;
        }
        v.shrink_to_fit();
        auto k = std::make_shared<const Bytes>(std::move(v));
        kept_.emplace(h, k);
        return k;
    }
    /// The bytes held now, and those of the copies not kept since the start
    std::pair<uint64_t, uint64_t> bytes() {
        std::lock_guard<std::mutex> g(mu_);
        uint64_t n = 0;
        for (const auto& [h, w] : kept_)
            if (const auto k = w.lock()) n += k->size();
        return {n, shared_};
    }

private:
    std::mutex mu_;
    std::unordered_multimap<size_t, std::weak_ptr<const Bytes>> kept_;
    size_t sweep_ = 1024;
    uint64_t shared_ = 0;
};

inline CodeStore& code_store() {
    static CodeStore* s = new CodeStore;   // (never freed: programs outlive the statics)
    return *s;
}

class SharedCode {
public:
    using value_type = uint8_t;
    const uint8_t* data() const { return p_ ? p_->data() : nullptr; }
    size_t size() const { return p_ ? p_->size() : 0; }
    bool empty() const { return !size(); }
    void clear() { p_.reset(); }
    void set(std::vector<uint8_t>&& v) { p_ = code_store().keep(std::move(v)); }
    operator const std::vector<uint8_t>&() const {
        static const std::vector<uint8_t>* none = new std::vector<uint8_t>;
        return p_ ? *p_ : *none;
    }

private:
    std::shared_ptr<const std::vector<uint8_t>> p_;
};

}  // namespace d3d
