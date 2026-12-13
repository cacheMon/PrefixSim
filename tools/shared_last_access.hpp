#pragma once
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

namespace prefixsim {
// One pinned metadata slot per active request, one reference per seen block.
// The free-list lives in dead slots, so request churn cannot grow history.
class SharedLastAccess {
 public:
  struct Record { uint64_t session=0, user=0; double time=0; };
  struct Previous { bool seen; Record record; };
  void ensure_block(std::size_t largest) {
    if (largest < blocks_.size()) return;
    if (largest > (std::numeric_limits<std::size_t>::max()-2)/2)
      throw std::length_error("prefix-id allocation would overflow size_t");
    blocks_.resize(largest*2+2,0);
  }
  void begin_request(Record record) {
    if (current_) throw std::logic_error("request already open");
    if (free_) {
      current_=free_;free_=static_cast<std::size_t>(slots_[current_].record.session);
      slots_[current_]={record,1};
    } else {
      slots_.push_back({record,1});current_=slots_.size()-1;
    }
  }
  Previous touch(std::size_t id) {
    if (!current_ || id>=blocks_.size()) throw std::logic_error("invalid touch");
    auto old=blocks_[id];
    Previous previous{old!=0,old?slots_[old].record:Record{}};
    if (old!=current_) {
      if (slots_[current_].refs==std::numeric_limits<std::size_t>::max())
        throw std::overflow_error("reference count overflow");
      ++slots_[current_].refs;blocks_[id]=current_;
      if(old)release(old);
    }
    return previous;
  }
  void end_request() {
    if(!current_)throw std::logic_error("no open request");
    release(current_);current_=0;
  }
  std::size_t allocated_bytes()const{return blocks_.capacity()*sizeof(std::size_t)+slots_.capacity()*sizeof(Slot);}
  std::size_t slot_high_water()const{return slots_.size()-1;}
 private:
  struct Slot{Record record;std::size_t refs;};
  void release(std::size_t i){if(--slots_[i].refs==0){slots_[i].record.session=static_cast<uint64_t>(free_);free_=i;}}
  static_assert(sizeof(std::size_t)<=sizeof(uint64_t),"unsupported size_t");
  std::vector<std::size_t> blocks_{0};
  std::vector<Slot> slots_{{{},0}};
  std::size_t current_=0,free_=0;
};
} // namespace prefixsim
