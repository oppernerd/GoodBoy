#pragma once
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <limits>
#include <type_traits>
#include <vector>

// The wire schema is field-by-field, little-endian. No native struct padding,
// pointer, size_t, SDL resource or host clock is part of the file.
class state_archive
{
	static_assert(sizeof(unsigned) == 4 && sizeof(float) == 4 && sizeof(double) == 8);
	static_assert(std::numeric_limits<float>::is_iec559 && std::numeric_limits<double>::is_iec559);
public:
	enum class mode { write, validate, read };
	explicit state_archive(mode operation, std::vector<uint8_t>& bytes)
		: operation_(operation), bytes_(bytes) {}
	bool saving() const { return operation_ == mode::write; }
	bool loading() const { return operation_ == mode::read; }
	bool good() const { return good_; }
	bool complete() const { return good_ && position_ == bytes_.size(); }
	void require(bool valid) { good_ &= valid; }
	// Byte-addressed hardware RAM contains no padding or native objects.
	void ram(uint8_t* data, size_t count)
	{
		if (!good_) return;
		if (saving()) bytes_.insert(bytes_.end(), data, data + count);
		else
		{
			if (position_ > bytes_.size() || count > bytes_.size() - position_)
			{ good_ = false; return; }
			if (loading()) std::memcpy(data, bytes_.data() + position_, count);
		}
		position_ += count;
	}

	// During validation, decode a subrange into caller-owned local objects
	// using the same field codecs and cursor. The outer archive stays in
	// validation mode: never pass live guest fields to this callback.
	template<class Visit> void read_local(Visit visit)
	{
		require(operation_ == mode::validate);
		if (!good_) return;
		state_archive local(mode::read, bytes_);
		local.position_ = position_;
		visit(local);
		position_ = local.position_;
		good_ = local.good_;
	}

	template<class... T> void operator()(T&... fields) { (field(fields), ...); }
	template<class T, class Predicate> void checked(T& value, Predicate valid)
	{
		T copy = saving() ? value : T{};
		scalar_field(copy, true);
		require(valid(copy));
		if (loading() && good_) value = copy;
	}
	template<class T> void bounded(T& value, T maximum)
	{
		checked(value, [maximum](T decoded) { return decoded <= maximum; });
	}
private:
	mode operation_;
	std::vector<uint8_t>& bytes_;
	size_t position_ = 0;
	bool good_ = true;

	template<class T> void scalar_field(T& value, bool assign)
	{
		if (!good_) return;
		if constexpr (std::is_enum_v<T>)
		{
			using U = std::underlying_type_t<T>;
			U bits = saving() ? static_cast<U>(value) : U{};
			scalar_field(bits, assign);
			if (assign && !saving() && good_) value = static_cast<T>(bits);
		}
		else if constexpr (std::is_same_v<T, bool>)
		{
			uint8_t bit = saving() && value ? 1 : 0;
			scalar_field(bit, true);
			require(bit <= 1);
			if (assign && !saving() && good_) value = bit != 0;
		}
		else if constexpr (std::is_floating_point_v<T>)
		{
			using U = std::conditional_t<sizeof(T) == 4, uint32_t, uint64_t>;
			U bits = saving() ? std::bit_cast<U>(value) : U{};
			scalar_field(bits, true);
			const T decoded = std::bit_cast<T>(bits);
			require(std::isfinite(decoded));
			if (assign && !saving() && good_) value = decoded;
		}
		else
		{
			static_assert(std::is_integral_v<T> && sizeof(T) <= sizeof(uint64_t));
			using U = std::make_unsigned_t<T>;
			U bits = saving() ? std::bit_cast<U>(value) : U{};
			if (saving())
				for (size_t i = 0; i < sizeof(T); ++i) bytes_.push_back(uint8_t(bits >> (8 * i)));
			else
			{
				if (position_ > bytes_.size() || sizeof(T) > bytes_.size() - position_)
				{ good_ = false; return; }
				for (size_t i = 0; i < sizeof(T); ++i)
					bits |= U(uint64_t(bytes_[position_ + i]) << (8 * i));
				if (assign) value = std::bit_cast<T>(bits);
			}
			position_ += sizeof(T);
		}
	}

	template<class T> void field(T& value)
	{
		if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>)
			scalar_field(value, loading());
		else if constexpr (std::is_array_v<T>)
			for (auto& item : value) field(item);
		else if constexpr (requires { value.state_fields(*this); })
			value.state_fields(*this);
		else
			state_fields(*this, value);
	}
	template<class T, size_t N> void field(std::array<T, N>& value)
	{
		for (auto& item : value) field(item);
	}
};

void cpu_state(state_archive&);
struct lcd_presentation_frame;
void ppu_state(state_archive&, lcd_presentation_frame* preview = nullptr);
void apu_state(state_archive&);
void ppu_state_refresh_debug();
void apu_state_refresh_debug();
void dma_state(state_archive&);
void memory_bus_state(state_archive&);
void memory_bus_state_rebind();
void timer_state(state_archive&);
void interrupts_state(state_archive&);
void serial_state(state_archive&);
void joypad_state(state_archive&);
void huc3_state_fields(state_archive&);
void mbc7_state_fields(state_archive&);
void cartridge_ir_state(state_archive&);
void rtc_state(state_archive&, bool restore_live);
void rtc_state_reanchor();
