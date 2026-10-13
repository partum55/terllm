// String-keyed dict that remembers insertion order, like a Python dict: assigning an existing key keeps its position, deleting and re-inserting moves it
// to the end. Erase is O(n); the dicts of the simulator are small.
#pragma once
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace terllm {

template <class V>
class OMap {
public:
    using Entry = std::pair<std::string, V>;
    V* find(const std::string& k) {
        auto it = idx_.find(k);
        return it == idx_.end() ? nullptr : &v_[it->second].second;
    }
    const V* find(const std::string& k) const {
        auto it = idx_.find(k);
        return it == idx_.end() ? nullptr : &v_[it->second].second;
    }
    bool contains(const std::string& k) const { return idx_.count(k) > 0; }
    V& operator[](const std::string& k) {                 // setdefault(k, V())
        if (auto* p = find(k)) return *p;
        idx_[k] = v_.size();
        v_.emplace_back(k, V());
        return v_.back().second;
    }
    void set(const std::string& k, V val) { (*this)[k] = std::move(val); }
    bool erase(const std::string& k) {
        auto it = idx_.find(k);
        if (it == idx_.end()) return false;
        v_.erase(v_.begin() + it->second);
        reindex();
        return true;
    }
    void clear() { v_.clear(); idx_.clear(); }
    size_t size() const { return v_.size(); }
    bool empty() const { return v_.empty(); }
    std::vector<std::string> keys() const {
        std::vector<std::string> out;
        for (auto& e : v_) out.push_back(e.first);
        return out;
    }
    auto begin() { return v_.begin(); }
    auto end() { return v_.end(); }
    auto begin() const { return v_.begin(); }
    auto end() const { return v_.end(); }
    bool operator==(const OMap& o) const {                // dict equality: order does not matter
        if (size() != o.size()) return false;
        for (auto& [k, val] : v_) {
            const V* p = o.find(k);
            if (!p || !(*p == val)) return false;
        }
        return true;
    }

private:
    void reindex() {
        idx_.clear();
        for (size_t i = 0; i < v_.size(); i++) idx_[v_[i].first] = i;
    }
    std::vector<Entry> v_;
    std::unordered_map<std::string, size_t> idx_;
};

}  // namespace terllm
