#include "session/message.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <optional>
#include <type_traits>
#include <utility>

namespace lichii::session {
namespace {

static_assert(std::endian::native == std::endian::little);

template <class T>
concept Aggregate = std::is_aggregate_v<T>;

template <class T>
inline constexpr bool kIsVector = false;
template <class T>
inline constexpr bool kIsVector<std::vector<T>> = true;

template <class T>
inline constexpr bool kIsVariant = false;
template <class... Ts>
inline constexpr bool kIsVariant<std::variant<Ts...>> = true;

class Writer {
public:
    template <class T>
    void Put(const T& value) {
        if constexpr (std::is_enum_v<T>) {
            Put(std::to_underlying(value));
        } else if constexpr (std::is_same_v<T, bool>) {
            Put(static_cast<u8>(value));
        } else if constexpr (std::is_arithmetic_v<T>) {
            const auto raw = std::bit_cast<std::array<u8, sizeof(T)>>(value);
            bytes_.insert(bytes_.end(), raw.begin(), raw.end());
        } else if constexpr (std::is_same_v<T, std::string>) {
            Put(static_cast<u32>(value.size()));
            bytes_.insert(bytes_.end(), value.begin(), value.end());
        } else if constexpr (std::is_same_v<T, UserId>) {
            bytes_.insert(bytes_.end(), value.begin(), value.end());
        } else if constexpr (kIsVector<T>) {
            Put(static_cast<u32>(value.size()));
            for (const auto& item : value) {
                Put(item);
            }
        } else if constexpr (kIsVariant<T>) {
            Put(static_cast<u8>(value.index()));
            std::visit([this](const auto& choice) { this->Put(choice); }, value);
        } else {
            static_assert(Aggregate<T>);
            const auto& [... fields] = value;
            (Put(fields), ...);
        }
    }

    std::vector<u8> bytes_;
};

class Reader {
public:
    explicit Reader(std::span<const u8> bytes) : bytes_{bytes} {}

    template <class T>
    void Get(T& value) {
        if constexpr (std::is_enum_v<T>) {
            std::underlying_type_t<T> raw{};
            Get(raw);
            Check(raw <= std::to_underlying(T::kLast), MessageError::BadValue);
            value = static_cast<T>(raw);
        } else if constexpr (std::is_same_v<T, bool>) {
            u8 raw{};
            Get(raw);
            Check(raw <= 1, MessageError::BadValue);
            value = raw == 1;
        } else if constexpr (std::is_arithmetic_v<T>) {
            if (const auto raw = Take(sizeof(T)); !raw.empty()) {
                std::memcpy(&value, raw.data(), sizeof(T));
            }
            if constexpr (std::is_floating_point_v<T>) {
                Check(std::isfinite(value), MessageError::BadValue);
            }
        } else if constexpr (std::is_same_v<T, std::string>) {
            const auto text = Take(GetCount());
            value.assign(text.begin(), text.end());
        } else if constexpr (std::is_same_v<T, UserId>) {
            std::ranges::copy(Take(value.size()), value.begin());
        } else if constexpr (std::is_same_v<T, std::vector<u8>>) {
            const auto raw = Take(GetCount());
            value.assign(raw.begin(), raw.end());
        } else if constexpr (kIsVector<T>) {
            // Grows with the bytes that are really there, not with the count that the message claims.
            for (u32 left = GetCount(); left > 0 && !error_; --left) {
                Get(value.emplace_back());
            }
        } else if constexpr (kIsVariant<T>) {
            GetChoice(value);
        } else {
            static_assert(Aggregate<T>);
            auto& [... fields] = value;
            (Get(fields), ...);
            if constexpr (requires { value.IsValid(); }) {
                Check(value.IsValid(), MessageError::BadValue);
            }
        }
    }

    std::optional<MessageError> Finish() {
        Check(bytes_.empty(), MessageError::WrongSize);
        return error_;
    }

private:
    void Check(bool good, MessageError error) {
        if (!good && !error_) {
            error_ = error;
        }
    }

    u32 GetCount() {
        u32 count{};
        Get(count);
        return count;
    }

    std::span<const u8> Take(size_t size) {
        Check(size <= bytes_.size(), MessageError::WrongSize);
        if (error_) {
            return {};
        }
        const auto taken = bytes_.first(size);
        bytes_ = bytes_.subspan(size);
        return taken;
    }

    template <class... Ts>
    void GetChoice(std::variant<Ts...>& value) {
        u8 index{};
        Get(index);
        Check(index < sizeof...(Ts), MessageError::BadValue);
        if (error_) {
            return;
        }
        u8 candidate = 0;
        ((candidate++ == index ? Get(value.template emplace<Ts>()) : void()), ...);
    }

    std::span<const u8> bytes_;
    std::optional<MessageError> error_;
};

template <class... Ts>
std::expected<std::vector<u8>, MessageError> EncodeAny(const std::variant<Ts...>& message) {
    Writer writer;
    writer.Put(u32{0});
    writer.Put(static_cast<u16>(LX_API_VERSION));
    std::visit(
        [&](const auto& body) {
            writer.Put(body.kType);
            writer.Put(body);
        },
        message);
    if (writer.bytes_.size() > LX_MAX_MESSAGE_SIZE) {
        return std::unexpected{MessageError::WrongSize};
    }
    const auto size = static_cast<u32>(writer.bytes_.size());
    std::memcpy(writer.bytes_.data(), &size, sizeof(size));
    return std::move(writer.bytes_);
}

template <class T, class Variant>
std::expected<Variant, MessageError> DecodeBody(std::span<const u8> body) {
    Reader reader{body};
    T message{};
    reader.Get(message);
    if (const auto error = reader.Finish()) {
        return std::unexpected{*error};
    }
    return message;
}

template <class... Ts>
consteval bool TypesAreUnique(std::type_identity<std::variant<Ts...>>) {
    std::array types{Ts::kType...};
    std::ranges::sort(types);
    return std::ranges::adjacent_find(types) == types.end();
}

template <class... Ts>
std::expected<std::variant<Ts...>, MessageError> DecodeAny(std::type_identity<std::variant<Ts...>> to,
                                                           std::span<const u8> bytes) {
    static_assert(TypesAreUnique(decltype(to){}));
    if (bytes.size() < sizeof(LxMessageHeader)) {
        return std::unexpected{MessageError::WrongSize};
    }
    const auto size = MessageSize(bytes.first<sizeof(LxMessageHeader)>());
    if (!size) {
        return std::unexpected{size.error()};
    }
    if (*size != bytes.size()) {
        return std::unexpected{MessageError::WrongSize};
    }
    LxMessageHeader header;
    std::memcpy(&header, bytes.data(), sizeof(header));

    std::expected<std::variant<Ts...>, MessageError> result = std::unexpected{MessageError::WrongType};
    const auto body = bytes.subspan(sizeof(header));
    ((header.type == Ts::kType ? void(result = DecodeBody<Ts, std::variant<Ts...>>(body)) : void()), ...);
    return result;
}

} // namespace

std::expected<std::vector<u8>, MessageError> Encode(const ToEmulator& message) {
    return EncodeAny(message);
}

std::expected<std::vector<u8>, MessageError> Encode(const ToFrontend& message) {
    return EncodeAny(message);
}

std::expected<ToEmulator, MessageError> DecodeToEmulator(std::span<const u8> bytes) {
    return DecodeAny(std::type_identity<ToEmulator>{}, bytes);
}

std::expected<ToFrontend, MessageError> DecodeToFrontend(std::span<const u8> bytes) {
    return DecodeAny(std::type_identity<ToFrontend>{}, bytes);
}

std::expected<u32, MessageError> MessageSize(std::span<const u8, sizeof(LxMessageHeader)> bytes) {
    LxMessageHeader header;
    std::memcpy(&header, bytes.data(), sizeof(header));
    if (header.version != LX_API_VERSION) {
        return std::unexpected{MessageError::WrongVersion};
    }
    if (header.size < sizeof(header) || header.size > LX_MAX_MESSAGE_SIZE) {
        return std::unexpected{MessageError::WrongSize};
    }
    return header.size;
}

} // namespace lichii::session
