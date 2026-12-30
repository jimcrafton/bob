#pragma once

#include "ast/ast.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace bob::sema {

// Finds a number by node id. Ids are dense within an arena, and each arena starts at a high round number
// (SemanticModel::kFirstModuleId), so there's a table for each value of the top byte, in pages made on first use.
class NodeIndex {
public:
    uint32_t get(ast::NodeId id) const
    {
        const std::vector<std::unique_ptr<Page>>& region = regions_[id >> 24];
        const size_t page = (id & 0xFFFFFF) / pageSize;
        return page < region.size() && region[page] != nullptr ? region[page]->numbers[id % pageSize] : 0;
    }

    uint32_t& at(ast::NodeId id)
    {
        std::vector<std::unique_ptr<Page>>& region = regions_[id >> 24];
        const size_t page = (id & 0xFFFFFF) / pageSize;
        if (page >= region.size()) {
            region.resize(page + 1);
        }
        if (region[page] == nullptr) {
            region[page] = std::make_unique<Page>();
        }
        return region[page]->numbers[id % pageSize];
    }

private:
    static constexpr size_t pageSize = 512;
    struct Page {
        uint32_t numbers[pageSize] = {};
    };

    std::vector<std::vector<std::unique_ptr<Page>>> regions_ = std::vector<std::vector<std::unique_ptr<Page>>>(256);
};

// A map from node ids with the parts of std::unordered_map's interface the model uses. Looking up reads an array
// instead of hashing, which is most of the analysis of a large unit otherwise. Values stay where they are while
// others are added. Iterates in the order the ids were added.
template <typename T>
class NodeMap {
public:
    using mapped_type = T;
    using value_type = std::pair<const ast::NodeId, T>;

    template <bool IsConst>
    class Iterator {
    public:
        using Map = std::conditional_t<IsConst, const NodeMap, NodeMap>;
        using iterator_category = std::forward_iterator_tag;
        using value_type = NodeMap::value_type;
        using difference_type = std::ptrdiff_t;
        using reference = std::conditional_t<IsConst, const value_type&, value_type&>;
        using pointer = std::conditional_t<IsConst, const value_type*, value_type*>;

        Iterator() = default;
        Iterator(Map* map, size_t at) : map_(map), at_(at) {}
        operator Iterator<true>() const { return {map_, at_}; }
        reference operator*() const { return map_->entry(at_); }
        pointer operator->() const { return &map_->entry(at_); }
        Iterator& operator++()
        {
            ++at_;
            return skipErased();
        }
        Iterator operator++(int)
        {
            Iterator before = *this;
            ++*this;
            return before;
        }
        friend bool operator==(const Iterator& a, const Iterator& b) { return a.at_ == b.at_; }

        Iterator& skipErased()
        {
            while (at_ < map_->entryCount_ && map_->index_.get(map_->entry(at_).first) != at_ + 1) {
                ++at_;
            }
            return *this;
        }

    private:
        Map* map_ = nullptr;
        size_t at_ = 0;
    };
    using iterator = Iterator<false>;
    using const_iterator = Iterator<true>;

    iterator begin() { return iterator(this, 0).skipErased(); }
    iterator end() { return {this, entryCount_}; }
    const_iterator begin() const { return const_iterator(this, 0).skipErased(); }
    const_iterator end() const { return {this, entryCount_}; }
    size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    size_t count(ast::NodeId id) const { return index_.get(id) != 0 ? 1 : 0; }

    iterator find(ast::NodeId id)
    {
        const uint32_t number = index_.get(id);
        return number != 0 ? iterator(this, number - 1) : end();
    }
    const_iterator find(ast::NodeId id) const
    {
        const uint32_t number = index_.get(id);
        return number != 0 ? const_iterator(this, number - 1) : end();
    }

    T& at(ast::NodeId id)
    {
        const uint32_t number = index_.get(id);
        return number != 0 ? entry(number - 1).second : throw std::out_of_range("NodeMap::at");
    }
    const T& at(ast::NodeId id) const { return const_cast<NodeMap*>(this)->at(id); }

    T& operator[](ast::NodeId id) { return try_emplace(id).first->second; }

    template <typename... Args>
    std::pair<iterator, bool> try_emplace(ast::NodeId id, Args&&... args)
    {
        uint32_t& number = index_.at(id);
        if (number != 0) {
            return {iterator(this, number - 1), false};
        }
        if (entryCount_ % blockSize == 0) {
            blocks_.emplace_back().reserve(blockSize);
        }
        blocks_.back().emplace_back(std::piecewise_construct, std::forward_as_tuple(id), std::forward_as_tuple(std::forward<Args>(args)...));
        number = static_cast<uint32_t>(++entryCount_);
        ++size_;
        return {iterator(this, entryCount_ - 1), true};
    }
    template <typename Value>
    std::pair<iterator, bool> emplace(ast::NodeId id, Value&& value)
    {
        return try_emplace(id, std::forward<Value>(value));
    }

    // The entry's place isn't used again.
    size_t erase(ast::NodeId id)
    {
        if (index_.get(id) == 0) {
            return 0;
        }
        index_.at(id) = 0;
        --size_;
        return 1;
    }

private:
    static constexpr size_t blockSize = 64;

    value_type& entry(size_t at) { return blocks_[at / blockSize][at % blockSize]; }
    const value_type& entry(size_t at) const { return blocks_[at / blockSize][at % blockSize]; }

    NodeIndex index_;
    // Each block is reserved whole, so nothing in it moves.
    std::vector<std::vector<value_type>> blocks_;
    size_t entryCount_ = 0;   // with the erased ones
    size_t size_ = 0;
};

// Node ids that were seen.
class NodeSet {
public:
    // False when it was there already.
    bool insert(ast::NodeId id)
    {
        uint32_t& bits = index_.at(id / 32);
        const uint32_t bit = 1u << (id % 32);
        const bool isNew = (bits & bit) == 0;
        bits |= bit;
        return isNew;
    }

private:
    NodeIndex index_;
};

}
