#pragma once

#include <algorithm>
#include <cstddef>
#include <memory>
#include <vector>

// A saved copy of a list that mostly grows between saves. Saves share one buffer for the part
// that has not changed, so hundreds of them cost little more than one.
template <class T>
class HistorySnapshot {
  public:
    HistorySnapshot() = default;

    // `shared` is the buffer of the previous save and is updated to the one used by this save.
    template <class Same>
    HistorySnapshot(std::vector<T> const& current,
                    std::shared_ptr<std::vector<T>>& shared,
                    Same same)
        : m_size(current.size()) {
        auto common = shared ? std::min(shared->size(), current.size()) : size_t{0};
        auto end = current.begin() + static_cast<std::ptrdiff_t>(common);

        if (!shared || !std::equal(current.begin(), end, shared->begin(), same))
            shared = std::make_shared<std::vector<T>>(current);
        else if (current.size() > shared->size())
            shared->insert(shared->end(), end, current.end());

        m_buffer = shared;
    }

    void restore(std::vector<T>& out) const {
        if (!m_buffer) {
            out.clear();
            return;
        }
        out.assign(m_buffer->begin(), m_buffer->begin() + static_cast<std::ptrdiff_t>(m_size));
    }

  private:
    std::shared_ptr<std::vector<T>> m_buffer;
    size_t m_size = 0;
};
