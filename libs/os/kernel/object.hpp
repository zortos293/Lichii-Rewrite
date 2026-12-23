#pragma once

#include <atomic>
#include <concepts>
#include <mutex>
#include <utility>
#include <vector>

#include "base/assert.hpp"
#include "base/types.hpp"

namespace lichii::os {

enum class ObjectType : u8 {
    Process,
    Thread,
    Event,
    WritableEvent,
    Session,
    Port,
    SharedMemory,
    TransferMemory,
    CodeMemory,
    ResourceLimit,
};

// Anything a handle can name. Make one with MakeRef and hold it by Ref: the last Ref deletes it.
// A class that handles are looked up by has a static kType.
class KObject {
public:
    KObject(const KObject&) = delete;
    KObject& operator=(const KObject&) = delete;

    ObjectType Type() const { return type_; }

protected:
    explicit KObject(ObjectType type) : type_(type) {}
    virtual ~KObject() = default;

private:
    template <class T>
    friend class Ref;

    void Retain() const { references_.fetch_add(1, std::memory_order_relaxed); }
    void Release() const {
        if (references_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            delete this;
        }
    }

    mutable std::atomic<u32> references_{0};
    const ObjectType type_;
};

template <class T>
class Ref {
public:
    Ref() = default;
    Ref(std::nullptr_t) {}
    // Another reference to an object that something already holds by Ref.
    explicit Ref(T* object) : object_(object) { Retain(); }
    Ref(const Ref& other) : Ref(other.object_) {}
    Ref(Ref&& other) noexcept : object_(std::exchange(other.object_, nullptr)) {}
    template <class U>
        requires std::convertible_to<U*, T*>
    Ref(Ref<U> other) : object_(std::exchange(other.object_, nullptr)) {}
    ~Ref() {
        if (object_) {
            static_cast<const KObject*>(object_)->Release();
        }
    }
    Ref& operator=(Ref other) noexcept {
        std::swap(object_, other.object_);
        return *this;
    }

    explicit operator bool() const { return object_ != nullptr; }
    T* Get() const { return object_; }
    T& operator*() const {
        LICHII_ASSERT(object_);
        return *object_;
    }
    T* operator->() const { return &**this; }

    friend bool operator==(const Ref& a, const Ref& b) { return a.object_ == b.object_; }

private:
    template <class U>
    friend class Ref;

    void Retain() const {
        if (object_) {
            static_cast<const KObject*>(object_)->Retain();
        }
    }

    T* object_ = nullptr;
};

template <class T, class... Args>
Ref<T> MakeRef(Args&&... args) {
    return Ref<T>{new T(std::forward<Args>(args)...)};
}

// The object as a T, or null when it is another kind.
template <class T>
Ref<T> Cast(const Ref<KObject>& object) {
    if constexpr (std::same_as<T, KObject>) {
        return object;
    } else {
        return object && object->Type() == T::kType ? Ref<T>{static_cast<T*>(object.Get())} : Ref<T>{};
    }
}

class Waitable;

// Told when an object is signaled. It is called under that object's lock, from any host thread, so it must
// not add or remove a waiter and must not block.
class Waiter {
public:
    virtual void OnSignal(Waitable& object) = 0;

protected:
    ~Waiter() = default;
};

// An object that svcWaitSynchronization takes. Add the waiter first and then look at IsSignaled(), or a
// signal in between is lost. After RemoveWaiter() returns, OnSignal() is not running and does not run again.
class Waitable : public KObject {
public:
    virtual bool IsSignaled() const = 0;

    void AddWaiter(Waiter& waiter);
    void RemoveWaiter(Waiter& waiter);

protected:
    using KObject::KObject;

    // Call after IsSignaled() became true.
    void NotifyWaiters();

private:
    std::mutex mutex_;
    std::vector<Waiter*> waiters_;
};

// Stays signaled until something clears it, as the console's events do.
class Event final : public Waitable {
public:
    static constexpr ObjectType kType = ObjectType::Event;

    Event() : Waitable(kType) {}

    bool IsSignaled() const override { return signaled_.load(std::memory_order_acquire); }
    void Signal();
    void Clear() { signaled_.store(false, std::memory_order_release); }
    // Clears it and says whether it was signaled.
    bool Reset() { return signaled_.exchange(false, std::memory_order_acq_rel); }

private:
    std::atomic<bool> signaled_{false};
};

} // namespace lichii::os
