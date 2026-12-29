#include <kj/devices.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <mutex>
#include <sstream>
#include <unordered_set>

namespace kj {
namespace {
constexpr const char* invalid_parameter_encoding =
    "Invalid device parameter encoding; expected b:0, b:1, i:<integer>, f:<decimal> or a number with its unit";

template<class T>
T number(std::string_view text) {
    T value{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
        throw Error(ErrorCode::format, invalid_parameter_encoding);
    return value;
}
}

bool valid_device_id(std::string_view id) noexcept {
    const auto letter_or_digit = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
    return !id.empty() && id.size() <= 96 && letter_or_digit(id.front()) && letter_or_digit(id.back()) &&
        id.find("..") == std::string_view::npos && std::ranges::all_of(id, [&](char c) {
            return letter_or_digit(c) || c == '-' || c == '.' || c == '_';
        });
}

void validate_device_state(const DeviceState& state) {
    if (state.type.empty() && state.schema == 0 && state.parameters.empty() &&
        state.opaque.empty() && state.audio_bindings.empty()) return;
    if (!valid_device_id(state.type) || state.type.find('.') == std::string::npos || state.schema == 0)
        throw Error(ErrorCode::invalid, "Invalid device type or schema");
    if (state.parameters.size() > device_max_parameters || state.opaque.size() > device_max_opaque ||
        state.audio_bindings.size() > device_max_audio_bindings)
        throw Error(ErrorCode::limit, "Device state exceeds its limit");
    std::string_view previous;
    for (const auto& entry : state.parameters) {
        const auto* real = std::get_if<double>(&entry.value);
        if (!valid_device_id(entry.id) || previous >= entry.id || (real && !std::isfinite(*real)))
            throw Error(ErrorCode::invalid, "Invalid, duplicate or unordered device parameter");
        previous = entry.id;
    }
    previous = {};
    for (const auto& entry : state.audio_bindings) {
        if (!valid_device_id(entry.id) || previous >= entry.id || entry.asset.value == 0 ||
            entry.asset.value > max_entity_id)
            throw Error(ErrorCode::invalid, "Invalid, duplicate or unordered device audio binding");
        previous = entry.id;
    }
}

std::string encode_parameter(const ParameterValue& value) {
    if (const auto* boolean = std::get_if<bool>(&value)) return *boolean ? "b:1" : "b:0";
    if (const auto* integer = std::get_if<std::int32_t>(&value)) return "i:" + std::to_string(*integer);
    char buffer[64];
    const auto encoded = std::to_chars(buffer, buffer + sizeof buffer, std::get<double>(value));
    if (encoded.ec != std::errc{}) throw Error(ErrorCode::format, "Could not encode device parameter");
    return "f:" + std::string(buffer, encoded.ptr);
}

ParameterValue decode_parameter(std::string_view text) {
    if (text == "b:0") return false;
    if (text == "b:1") return true;
    if (text.starts_with("i:")) return number<std::int32_t>(text.substr(2));
    if (text.starts_with("f:")) {
        const auto value = number<double>(text.substr(2));
        if (std::isfinite(value)) return value;
    }
    throw Error(ErrorCode::format, invalid_parameter_encoding);
}

std::optional<ParameterQuantity> decode_quantity(std::string_view text) {
    const auto digits = text.starts_with('-') ? text.substr(1) : text;
    if (digits.empty() || ((digits.front() < '0' || digits.front() > '9') && digits.front() != '.')) return {};
    double number{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), number);
    if (parsed.ec != std::errc{} || !std::isfinite(number)) return {};
    const auto unit = text.substr(static_cast<std::size_t>(parsed.ptr - text.data()));
    if (unit.empty() || unit.size() > 16) return {};
    return ParameterQuantity{number, std::string(unit)};
}

ParameterValue resolve_quantity(const ParameterDescriptor& descriptor, const ParameterQuantity& quantity) {
    if (quantity.unit.empty()) {
        ParameterValue value = quantity.number;
        if (descriptor.kind != ParameterKind::continuous) {
            if (descriptor.kind == ParameterKind::boolean) throw Error(ErrorCode::invalid, "This parameter is on or off");
            if (quantity.number != std::round(quantity.number) || std::abs(quantity.number) > INT32_MAX)
                throw Error(ErrorCode::invalid, "This parameter takes whole numbers");
            value = static_cast<std::int32_t>(quantity.number);
        }
        validate_parameter(descriptor, value);
        return value;
    }
    const auto lower = [](std::string_view text) {
        std::string result(text);
        for (auto& c : result) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        return result;
    };
    if (descriptor.unit.empty() || (descriptor.kind != ParameterKind::continuous && descriptor.kind != ParameterKind::integer))
        throw Error(ErrorCode::invalid, "This parameter takes no unit");
    const auto expected = lower(descriptor.unit), given = lower(quantity.unit);
    auto number = quantity.number;
    if ((expected == "hz" && given == "khz") || (expected == "ms" && given == "s")) number *= 1000;
    else if (given != expected && !(given == "db" && expected.starts_with("db")))
        throw Error(ErrorCode::invalid, "This parameter is in " + std::string(descriptor.unit));
    if (!(number >= descriptor.minimum && number <= descriptor.maximum)) {
        std::ostringstream message;
        message << "This parameter ranges from " << descriptor.minimum << " to " << descriptor.maximum << ' ' << descriptor.unit;
        throw Error(ErrorCode::invalid, message.str());
    }
    if (descriptor.kind == ParameterKind::continuous) return number;
    if (number != std::round(number)) throw Error(ErrorCode::invalid, "This parameter takes whole numbers");
    return static_cast<std::int32_t>(number);
}

std::string parameter_text(const ParameterDescriptor& descriptor, const ParameterValue& value) {
    if (const auto* on = std::get_if<bool>(&value)) return *on ? "On" : "Off";
    if (const auto* whole = std::get_if<std::int32_t>(&value))
        for (const auto& choice : descriptor.choices) if (choice.value == *whole) return std::string(choice.label);
    std::ostringstream text;
    std::visit([&](auto number) { text << number; }, value);
    if (!descriptor.unit.empty() && descriptor.unit != "normalized")
        text << (descriptor.unit.starts_with(':') || descriptor.unit == "%" ? "" : " ") << descriptor.unit;
    return text.str();
}

ParameterValue parameter_from_text(const ParameterDescriptor& descriptor, std::string_view source) {
    std::string text;
    for (const char c : source) if (c != ' ') text += c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    if (text.starts_with('+')) text.erase(0, 1);
    const auto same = [&](std::string_view label) {
        std::string plain;
        for (const char c : label) if (c != ' ') plain += c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        return plain == text;
    };
    if (descriptor.kind == ParameterKind::boolean) {
        if (same("on")) return true;
        if (same("off")) return false;
        throw Error(ErrorCode::invalid, "This parameter is On or Off");
    }
    if (descriptor.kind == ParameterKind::choice) {
        std::string labels;
        for (const auto& choice : descriptor.choices) {
            if (same(choice.label)) return choice.value;
            labels += (labels.empty() ? "" : ", ") + std::string(choice.label);
        }
        throw Error(ErrorCode::invalid, "This parameter takes " + labels);
    }
    auto quantity = decode_quantity(text);
    if (!quantity) quantity = decode_quantity(text + "x"); // A number alone is in the unit of the parameter.
    if (!quantity) throw Error(ErrorCode::invalid, "This parameter takes a number");
    if (quantity->unit != "x") return resolve_quantity(descriptor, *quantity);
    ParameterValue value = quantity->number;
    if (descriptor.kind == ParameterKind::integer) {
        if (quantity->number != std::round(quantity->number) || std::abs(quantity->number) > INT32_MAX)
            throw Error(ErrorCode::invalid, "This parameter takes whole numbers");
        value = static_cast<std::int32_t>(quantity->number);
    }
    validate_parameter(descriptor, value);
    return value;
}

double scale_position(ParameterScale scale, double minimum, double maximum, double value) noexcept {
    if (!(minimum < maximum)) return 0;
    if (scale == ParameterScale::logarithmic) return std::log(std::max(value, minimum * 1e-3) / minimum) / std::log(maximum / minimum);
    const auto share = (value - minimum) / (maximum - minimum);
    return scale == ParameterScale::quadratic ? std::copysign(std::sqrt(std::abs(share)), share) : share;
}

double scale_value(ParameterScale scale, double minimum, double maximum, double position) noexcept {
    if (scale == ParameterScale::logarithmic) return minimum * std::pow(maximum / minimum, position);
    return minimum + (scale == ParameterScale::quadratic ? position * std::abs(position) : position) * (maximum - minimum);
}

double automation_progress(int curve, double position) noexcept {
    if (curve == 0) return position;
    const auto bend = curve * .08;
    return std::expm1(bend * position) / std::expm1(bend);
}

int automation_encode(const ParameterDescriptor& descriptor, double value) {
    return static_cast<int>(std::lround(descriptor.scale == ParameterScale::normalized
        ? scale_position(descriptor.scale, descriptor.minimum, descriptor.maximum, value) * automation_normalized
        : value * automation_units));
}

double automation_decode(const ParameterDescriptor& descriptor, int stored) noexcept {
    return descriptor.scale == ParameterScale::normalized
        ? scale_value(descriptor.scale, descriptor.minimum, descriptor.maximum, static_cast<double>(stored) / automation_normalized)
        : static_cast<double>(stored) / automation_units;
}

void validate_parameter(const ParameterDescriptor& descriptor, const ParameterValue& value) {
    const bool type_matches = descriptor.kind == ParameterKind::boolean ? std::holds_alternative<bool>(value)
        : descriptor.kind == ParameterKind::continuous ? std::holds_alternative<double>(value)
        : std::holds_alternative<std::int32_t>(value);
    const auto number = std::visit([](auto item) { return static_cast<double>(item); }, value);
    if (!type_matches || !std::isfinite(number) || number < descriptor.minimum || number > descriptor.maximum)
        throw Error(ErrorCode::invalid, "Device parameter has an invalid type or value");
    if (descriptor.kind == ParameterKind::choice &&
        std::ranges::find(descriptor.choices, std::get<std::int32_t>(value), &ParameterChoice::value) == descriptor.choices.end())
        throw Error(ErrorCode::invalid, "Unknown device parameter option");
}

bool satisfies(ParameterRelation relation, const ParameterValue& value, const ParameterValue& other) {
    const auto number = [](const ParameterValue& item) { return std::visit([](auto v) { return static_cast<double>(v); }, item); };
    const auto a = number(value), b = number(other);
    switch (relation) {
    case ParameterRelation::less: return a < b;
    case ParameterRelation::less_or_equal: return a <= b;
    case ParameterRelation::greater: return a > b;
    case ParameterRelation::greater_or_equal: return a >= b;
    }
    return false;
}

namespace {
// DEVICE-001: published rules must name another parameter of the same provider with a usable kind.
void check_semantics(const InstrumentProvider& provider, const ParameterDescriptor& parameter) {
    const auto other = [&](std::string_view id) -> const ParameterDescriptor& {
        const auto found = std::ranges::find(provider.parameters, id, &ParameterDescriptor::id);
        if (found == provider.parameters.end() || found->id == parameter.id)
            throw Error(ErrorCode::invalid, "A parameter rule names an unknown parameter");
        return *found;
    };
    if (!parameter.description.empty() && !valid_name(parameter.description))
        throw Error(ErrorCode::invalid, "Invalid parameter description");
    if (parameter.response > ParameterResponse::bend_range ||
        (parameter.response != ParameterResponse::note &&
         (!provider.modulation || (parameter.kind != ParameterKind::integer && parameter.kind != ParameterKind::continuous))))
        throw Error(ErrorCode::invalid, "Invalid parameter response");
    // A choice may carry a linear scale so that lanes saved before it became a choice keep their positions.
    if (parameter.scale > ParameterScale::quadratic ||
        (parameter.scale != ParameterScale::normalized &&
         (parameter.kind == ParameterKind::boolean || !(parameter.minimum < parameter.maximum) ||
          std::max(std::abs(parameter.minimum), std::abs(parameter.maximum)) > 1'000'000)) ||
        (parameter.scale == ParameterScale::quadratic && parameter.kind == ParameterKind::choice) ||
        (parameter.scale == ParameterScale::logarithmic && (parameter.kind == ParameterKind::choice || !(parameter.minimum > 0))))
        throw Error(ErrorCode::invalid, "Invalid parameter scale");
    if (parameter.constraints.size() > 8 || parameter.active_when.size() > 8)
        throw Error(ErrorCode::invalid, "Too many parameter rules");
    for (const auto& constraint : parameter.constraints) {
        const auto& target = other(constraint.parameter);
        const auto numeric = [](ParameterKind kind) { return kind == ParameterKind::integer || kind == ParameterKind::continuous; };
        if (constraint.relation > ParameterRelation::greater_or_equal || !numeric(parameter.kind) || !numeric(target.kind))
            throw Error(ErrorCode::invalid, "Constraints relate numeric parameters");
    }
    for (const auto& condition : parameter.active_when) {
        const auto& target = other(condition.parameter);
        if (target.kind == ParameterKind::continuous || condition.values.empty() || condition.values.size() > 64)
            throw Error(ErrorCode::invalid, "Conditions need a boolean, integer or choice parameter and values");
        for (const auto value : condition.values) {
            if (target.kind != ParameterKind::boolean) validate_parameter(target, value);
            else if (value != 0 && value != 1) throw Error(ErrorCode::invalid, "Boolean conditions use 0 or 1");
        }
    }
}

bool valid_choice(const ParameterChoice& choice) { return valid_name(choice.label) && (choice.group.empty() || valid_name(choice.group)); }

bool valid_field(const ParameterDescriptor& field) {
    return valid_device_id(field.id) && field.kind <= ParameterKind::choice && valid_name(field.label) &&
           (field.unit.empty() || valid_name(field.unit)) && (field.description.empty() || valid_name(field.description)) &&
           std::isfinite(field.minimum) && std::isfinite(field.maximum) && std::isfinite(field.step) && field.step >= 0 &&
           field.minimum <= field.maximum && field.binding.empty() && field.active_when.empty() && field.constraints.empty() &&
           std::ranges::all_of(field.choices, valid_choice);
}

// API-010: operation tables are data the catalog validates before anything can invoke them.
void check_operations(const InstrumentProvider& provider) {
    if (provider.operations.size() > device_max_operations) throw Error(ErrorCode::invalid, "Too many device operations");
    for (const auto& operation : provider.operations) {
        const bool mutation = operation.kind == DeviceOperationKind::mutation;
        if (!valid_device_id(operation.id) || !valid_name(operation.label) || !valid_name(operation.description) ||
            (!operation.preconditions.empty() && !valid_name(operation.preconditions)) ||
            operation.kind > DeviceOperationKind::query || (mutation ? !operation.mutate || operation.query || !operation.results.empty()
                                                                     : !operation.query || operation.mutate || operation.results.empty()) ||
            operation.arguments.size() > 16 || operation.results.size() > 16 ||
            (operation.reads_audio && provider.audio_bindings.empty()) ||
            (operation.offered && (!mutation || std::ranges::any_of(operation.arguments, [](const auto& field) {
                return field.kind != ParameterKind::choice;
            }))) ||
            std::ranges::count(provider.operations, operation.id, &DeviceOperation::id) != 1)
            throw Error(ErrorCode::invalid, "Invalid device operation descriptor");
        for (const auto fields : {operation.arguments, operation.results}) {
            std::unordered_set<std::string_view> ids;
            for (const auto& field : fields) {
                if (!valid_field(field) || !ids.insert(field.id).second)
                    throw Error(ErrorCode::invalid, "Invalid device operation field");
                validate_parameter(field, field.initial);
            }
        }
    }
    if (const auto& support = provider.from_audio; support &&
        (!support->make ||
         std::ranges::find(provider.audio_bindings, support->binding, &AudioBindingDescriptor::id) == provider.audio_bindings.end()))
        throw Error(ErrorCode::invalid, "Invalid audio selection support");
    if (const auto& divisions = provider.divisions; divisions &&
        (!divisions->read || !divisions->write || !divisions->maximum || !valid_name(divisions->label) ||
         std::ranges::find(provider.audio_bindings, divisions->binding, &AudioBindingDescriptor::id) == provider.audio_bindings.end()))
        throw Error(ErrorCode::invalid, "Invalid source divisions");
}

// ADR-067: what a running device offers besides its saved parameters.
void check_live_surface(const InstrumentProvider& provider) {
    if (provider.listening.size() > device_max_listening || provider.readings.size() > device_max_readings || provider.signals.size() > device_max_signals ||
        (!provider.listening.empty() && !provider.in_place_changes) ||
        ((provider.in_place_changes || provider.timed_parameters || !provider.readings.empty() || !provider.signals.empty()) && !provider.create_processor))
        throw Error(ErrorCode::invalid, "Invalid running device capabilities");
    std::unordered_set<std::string_view> ids;
    for (const auto& parameter : provider.parameters) {
        ids.insert(parameter.id);
        if (parameter.restarts && parameter.automatable)
            throw Error(ErrorCode::invalid, "A parameter that needs a new instance cannot be automated");
    }
    for (const auto& control : provider.listening) {
        if (!valid_field(control) || !ids.insert(control.id).second) throw Error(ErrorCode::invalid, "Invalid listening control");
        validate_parameter(control, control.initial);
    }
    ids.clear();
    for (const auto& reading : provider.readings)
        if (!valid_device_id(reading.id) || !ids.insert(reading.id).second || !valid_name(reading.label) ||
            (!reading.unit.empty() && !valid_name(reading.unit)) || !std::isfinite(reading.minimum) ||
            !std::isfinite(reading.maximum) || !(reading.minimum < reading.maximum) ||
            (!reading.description.empty() && !valid_name(reading.description)))
            throw Error(ErrorCode::invalid, "Invalid reading descriptor");
    ids.clear();
    for (const auto& signal : provider.signals)
        if (!valid_device_id(signal.id) || !ids.insert(signal.id).second || !valid_name(signal.label) ||
            (!signal.description.empty() && !valid_name(signal.description)))
            throw Error(ErrorCode::invalid, "Invalid signal descriptor");
}

// An estimate of the memory and JSON text that one descriptor takes, counting escaping.
std::size_t descriptor_bytes(const ParameterDescriptor& field) {
    auto bytes = 320 + 2 * (field.id.size() + field.label.size() + field.unit.size() + field.binding.size() +
                            field.group.size() + field.description.size());
    for (const auto& condition : field.active_when) bytes += 48 + 2 * condition.parameter.size() + 12 * condition.values.size();
    for (const auto& constraint : field.constraints) bytes += 64 + 2 * constraint.parameter.size();
    for (const auto& choice : field.choices) bytes += 48 + 2 * (choice.label.size() + choice.group.size());
    return bytes;
}

std::string kibibytes(std::size_t bytes) { return std::to_string((bytes + 1023) / 1024) + " KiB"; }

// Bounds what one provider may describe. The size of a discovery reply is bounded where the reply is built (ADR-060).
std::size_t provider_bytes(const InstrumentProvider& provider) {
    const auto name = "The plug-in \"" + std::string(provider.name) + "\" ";
    std::size_t bytes = 8192, operations = 0;
    for (const auto& field : provider.parameters) {
        const auto size = descriptor_bytes(field);
        if (size > device_max_descriptor_bytes)
            throw Error(ErrorCode::limit, name + "describes parameter " + std::string(field.id) + " with " + kibibytes(size) +
                                              ". One parameter can use " + kibibytes(device_max_descriptor_bytes));
        bytes += size;
    }
    for (const auto& operation : provider.operations) {
        operations += 256 + 2 * (operation.id.size() + operation.label.size() + operation.description.size() +
                                 operation.preconditions.size() + provider.id.size());
        for (const auto fields : {operation.arguments, operation.results})
            for (const auto& field : fields) operations += descriptor_bytes(field);
    }
    if (operations > device_max_descriptor_bytes)
        throw Error(ErrorCode::limit, name + "describes its operations with " + kibibytes(operations) + ". They can use " +
                                          kibibytes(device_max_descriptor_bytes));
    bytes += operations;
    if (bytes > device_max_description_bytes)
        throw Error(ErrorCode::limit, name + "needs " + kibibytes(bytes) + " of parameter descriptions. One plug-in can use " +
                                          kibibytes(device_max_description_bytes));
    return bytes;
}

// `candidate` joins the providers already registered in this session.
void check_admission(std::span<const InstrumentProvider* const> registered, const InstrumentProvider& candidate) {
    const auto needed = provider_bytes(candidate);
    std::size_t used = 0;
    for (const auto* provider : registered) used += provider_bytes(*provider);
    const auto available = device_session_description_bytes - std::min(used, device_session_description_bytes);
    if (needed > available)
        throw Error(ErrorCode::limit, "The plug-in \"" + std::string(candidate.name) + "\" needs " + kibibytes(needed) +
                                          " of parameter descriptions. This session uses " + kibibytes(used) + " of " +
                                          kibibytes(device_session_description_bytes) + ", so " + kibibytes(available) +
                                          " are available");
}
}

DeviceCatalog::DeviceCatalog(std::span<const InstrumentProvider* const> instruments, std::string_view default_type,
                             HistoricalInstrument historical)
    : instruments_(instruments.begin(), instruments.end()), default_(default_type), historical_(historical) {
    if (std::ranges::find(instruments_, nullptr) != instruments_.end())
        throw Error(ErrorCode::invalid, "Invalid instrument registration");
    for (const auto* instrument : instruments_) {
        if (!valid_device_id(instrument->id) || !valid_name(instrument->name) ||
            (!instrument->publisher.empty() && !valid_name(instrument->publisher)) ||
            (!instrument->version.empty() && !valid_name(instrument->version)) ||
            (!instrument->fingerprint.empty() && !valid_name(instrument->fingerprint)) ||
            (int(instrument->prepare != nullptr) + int(instrument->prepare_with_audio != nullptr) +
             int(instrument->create_processor != nullptr)) != 1 ||
            (instrument->audio_bindings.empty() ? instrument->prepare_with_audio != nullptr
                                                : instrument->prepare != nullptr || instrument->isolated_processing) ||
            instrument->audio_bindings.size() > device_max_audio_bindings ||
            instrument->post_note_seconds > device_max_tail_seconds ||
            !instrument->schema || instrument->parameters.size() > (instrument->sparse_parameters ? device_max_descriptors : device_max_parameters) ||
            std::ranges::count(instruments_, instrument->id, &InstrumentProvider::id) != 1 ||
            instrument->id == audio_only_type || (instrument->modulation && instrument->create_processor))
            throw Error(ErrorCode::invalid, "Invalid instrument registration");
        std::unordered_set<std::string_view> ids;
        for (const auto& parameter : instrument->parameters) {
            if (!valid_device_id(parameter.id) || !ids.insert(parameter.id).second ||
                parameter.kind > ParameterKind::choice ||
                !valid_name(parameter.label) || (!parameter.unit.empty() && !valid_name(parameter.unit)) ||
                (!parameter.group.empty() && !valid_name(parameter.group)) ||
                !std::isfinite(parameter.minimum) || !std::isfinite(parameter.maximum) ||
                !std::isfinite(parameter.step) || parameter.step < 0 ||
                !std::ranges::all_of(parameter.choices, valid_choice))
                throw Error(ErrorCode::invalid, "Invalid parameter descriptor");
            validate_parameter(parameter, parameter.initial);
            if (!parameter.binding.empty() && (parameter.kind == ParameterKind::boolean ||
                    parameter.kind == ParameterKind::choice || !(parameter.minimum < parameter.maximum) ||
                    std::ranges::find(instrument->audio_bindings, parameter.binding, &AudioBindingDescriptor::id) ==
                        instrument->audio_bindings.end()))
                throw Error(ErrorCode::invalid, "Invalid parameter audio position");
            check_semantics(*instrument, parameter);
        }
        check_operations(*instrument);
        check_live_surface(*instrument);
        for (const auto& binding : instrument->audio_bindings) {
            if (!valid_device_id(binding.id) || !valid_name(binding.label) || binding.max_channels == 0 ||
                std::ranges::count(instrument->audio_bindings, binding.id, &AudioBindingDescriptor::id) != 1)
                throw Error(ErrorCode::invalid, "Invalid instrument audio binding descriptor");
            const auto level = std::ranges::find(instrument->parameters, binding.level, &ParameterDescriptor::id);
            if (!binding.level.empty() && (level == instrument->parameters.end() || level->kind != ParameterKind::continuous))
                throw Error(ErrorCode::invalid, "An audio binding names a level that is not a real parameter");
        }
        validate_device_state(defaults(instrument->id));
    }
    for (std::size_t i = 0; i < instruments_.size(); ++i) check_admission(std::span(instruments_).first(i), *instruments_[i]);
    if (!default_.empty() && !find(default_)) throw Error(ErrorCode::invalid, "Default instrument is unavailable");
    if (!historical_.type.empty()) {
        const auto* provider = find(historical_.type);
        if (!provider || !std::isfinite(historical_.live_scale) || historical_.live_scale < 0)
            throw Error(ErrorCode::invalid, "Invalid historical instrument capability");
        historical_.type = provider->id;
    }
}

StereoKernel EffectProvider::checked_kernel(int value) const {
    if (value < minimum || value > maximum) throw Error(ErrorCode::invalid, "Invalid effect value");
    const auto kernel = prepare(value);
    if (!kernel.process || !std::isfinite(kernel.coefficient))
        throw Error(ErrorCode::invalid, "Effect preparation failed");
    return kernel;
}

const EffectProvider* DeviceCatalog::effect(std::string_view id) const noexcept {
    for (auto* provider : effects_) if (provider->id == id) return provider;
    return nullptr;
}

void DeviceCatalog::register_effect(const EffectProvider& p) {
    if (!valid_device_id(p.id) || !valid_name(p.name) || !valid_name(p.control) || !p.prepare ||
        p.minimum > p.initial || p.maximum < p.initial || effect(p.id) || find(p.id) || processor_effect(p.id) ||
        p.id == audio_only_type)
        throw Error(ErrorCode::invalid, "Invalid or duplicate effect descriptor");
    effects_.push_back(&p);
}

DeviceCatalog::DeviceCatalog(const DeviceCatalog& other) {
    std::shared_lock lock(other.mutex_);
    instruments_ = other.instruments_;
    owned_ = other.owned_;
    default_ = other.default_;
    effects_ = other.effects_;
    processor_effects_ = other.processor_effects_;
    owned_effects_ = other.owned_effects_;
    historical_ = other.historical_;
    presets_ = other.presets_;
}

bool valid_preset_id(std::string_view id) noexcept {
    return id.size() == 64 && std::ranges::all_of(id, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

void DeviceCatalog::use_presets(std::shared_ptr<const DevicePresets> presets) {
    std::unique_lock lock(mutex_);
    presets_ = std::move(presets);
}

DevicePreset DeviceCatalog::preset(std::string_view id) const {
    std::shared_ptr<const DevicePresets> presets;
    {
        std::shared_lock lock(mutex_);
        presets = presets_;
    }
    if (!valid_preset_id(id)) throw Error(ErrorCode::invalid, "Invalid preset ID");
    if (!presets) throw Error(ErrorCode::missing, "No preset library is available");
    return presets->find(id);
}

namespace {
DeviceState provider_defaults(const InstrumentProvider& provider) {
    DeviceState state{std::string(provider.id), provider.schema};
    if (provider.initial_state) state = provider.initial_state();
    validate_device_state(state);
    if (state.type != provider.id || state.schema != provider.schema)
        throw Error(ErrorCode::invalid, "Invalid default device identity");
    if (provider.sparse_parameters) return state;
    for (const auto& descriptor : provider.parameters)
        state.parameters.push_back({std::string(descriptor.id), descriptor.initial});
    std::ranges::sort(state.parameters, {}, &DeviceParameter::id);
    return state;
}

const ParameterDescriptor& provider_parameter(const InstrumentProvider& provider, std::string_view id) {
    const auto found = std::ranges::find(provider.parameters, id, &ParameterDescriptor::id);
    if (found == provider.parameters.end()) throw Error(ErrorCode::invalid, "Unknown device parameter");
    return *found;
}

const AudioBindingDescriptor& provider_binding(const InstrumentProvider& provider, std::string_view id) {
    const auto found = std::ranges::find(provider.audio_bindings, id, &AudioBindingDescriptor::id);
    if (found == provider.audio_bindings.end()) throw Error(ErrorCode::invalid, "Unknown device audio binding");
    return *found;
}
}

void DeviceCatalog::admit_effect(std::shared_ptr<const InstrumentProvider> provider) {
    // An effect starts before anything is bound to it, so its audio is always optional (ADR-096).
    if (!provider || !provider->create_processor || std::ranges::any_of(provider->audio_bindings, &AudioBindingDescriptor::required))
        throw Error(ErrorCode::invalid, "Processor effects require a retained processor whose audio bindings are optional");
    const DeviceCatalog validated({provider.get()}, {});
    (void)validated;
    std::unique_lock lock(mutex_);
    const auto taken = [&](std::string_view id) {
        return std::ranges::find(instruments_, id, &InstrumentProvider::id) != instruments_.end() ||
               std::ranges::find(processor_effects_, id, &InstrumentProvider::id) != processor_effects_.end() ||
               std::ranges::find(effects_, id, &EffectProvider::id) != effects_.end();
    };
    if (taken(provider->id))
        throw Error(ErrorCode::conflict, "This effect identity is already registered for this session");
    if (owned_effects_.size() == 64)
        throw Error(ErrorCode::limit, "This session supports up to 64 additional effect registrations");
    auto inventory = instruments_;
    inventory.insert(inventory.end(), processor_effects_.begin(), processor_effects_.end());
    check_admission(inventory, *provider);
    processor_effects_.reserve(processor_effects_.size() + 1);
    owned_effects_.push_back(std::move(provider));
    processor_effects_.push_back(owned_effects_.back().get());
}

const InstrumentProvider* DeviceCatalog::processor_effect(std::string_view type) const noexcept {
    std::shared_lock lock(mutex_);
    const auto found = std::ranges::find(processor_effects_, type, &InstrumentProvider::id);
    return found == processor_effects_.end() ? nullptr : *found;
}

std::vector<const InstrumentProvider*> DeviceCatalog::processor_effects() const {
    std::shared_lock lock(mutex_);
    return processor_effects_;
}

DeviceState DeviceCatalog::effect_defaults(std::string_view type) const {
    const auto* provider = processor_effect(type);
    if (!provider) throw Error(ErrorCode::missing, "Effect provider is unavailable");
    return provider_defaults(*provider);
}

DeviceState DeviceCatalog::effective_effect(const DeviceState& original, Check check) const {
    const auto* provider = processor_effect(original.type);
    if (!provider || (provider->schema != original.schema && !provider->migrate))
        throw Error(ErrorCode::missing, "Effect provider or state schema is unavailable: " + original.type);
    auto state = original.schema == provider->schema ? original : provider->migrate(original);
    validate_device_state(state);
    if (state.type != provider->id || state.schema != provider->schema)
        throw Error(ErrorCode::invalid, "Invalid migrated effect identity");
    for (const auto& entry : state.audio_bindings) provider_binding(*provider, entry.id);
    for (const auto& entry : state.parameters) validate_parameter(provider_parameter(*provider, entry.id), entry.value);
    for (const auto& descriptor : provider->parameters)
        if (!provider->sparse_parameters && !device_value(state, descriptor.id)) {
            const auto position = std::ranges::lower_bound(state.parameters, descriptor.id, {}, &DeviceParameter::id);
            state.parameters.insert(position, {std::string(descriptor.id), descriptor.initial});
        }
    if (provider->validate && check == Check::complete) provider->validate(state);
    return state;
}

const ParameterDescriptor& DeviceCatalog::effect_parameter(const DeviceState& state, std::string_view id) const {
    const auto* provider = processor_effect(state.type);
    if (!provider) throw Error(ErrorCode::missing, "Effect provider is unavailable");
    return provider_parameter(*provider, id);
}

const AudioBindingDescriptor& DeviceCatalog::effect_audio_binding(const DeviceState& state, std::string_view id) const {
    const auto* provider = processor_effect(state.type);
    if (!provider) throw Error(ErrorCode::missing, "Effect provider is unavailable");
    return provider_binding(*provider, id);
}

int DeviceCatalog::effective_automation(const DeviceState& state, std::string_view parameter, int value) const {
    const auto* provider = processor_effect(state.type);
    return provider && provider->schema != state.schema && provider->migrate_automation
        ? provider->migrate_automation(state, parameter, value) : value;
}

std::string_view DeviceCatalog::effective_parameter(const DeviceState& state, std::string_view parameter) const {
    const auto* provider = processor_effect(state.type);
    return provider && provider->schema != state.schema && provider->migrate_parameter
        ? provider->migrate_parameter(state, parameter) : parameter;
}

std::vector<const InstrumentProvider*> DeviceCatalog::instruments() const {
    std::shared_lock lock(mutex_);
    return instruments_;
}

void DeviceCatalog::admit(std::shared_ptr<const InstrumentProvider> provider) {
    const DeviceCatalog validated({provider.get()}, {});
    (void)validated;
    std::unique_lock lock(mutex_);
    if (std::ranges::find(instruments_, provider->id, &InstrumentProvider::id) != instruments_.end() ||
        std::ranges::find(processor_effects_, provider->id, &InstrumentProvider::id) != processor_effects_.end())
        throw Error(ErrorCode::conflict, "This instrument identity is already registered for this session");
    if (owned_.size() == 32)
        throw Error(ErrorCode::limit, "This session supports up to 32 additional instrument registrations");
    auto registered = instruments_;
    registered.insert(registered.end(), processor_effects_.begin(), processor_effects_.end());
    check_admission(registered, *provider);
    instruments_.reserve(instruments_.size() + 1);
    owned_.push_back(std::move(provider));
    instruments_.push_back(owned_.back().get());
}

const InstrumentProvider* DeviceCatalog::find(std::string_view type) const noexcept {
    std::shared_lock lock(mutex_);
    const auto found = std::ranges::find(instruments_, type, &InstrumentProvider::id);
    return found == instruments_.end() ? nullptr : *found;
}

const InstrumentProvider* DeviceCatalog::resolve(const DeviceState& state) const noexcept {
    const auto* provider = find(state.type.empty() ? std::string_view(default_) : std::string_view(state.type));
    return provider && (state.type.empty() || provider->schema == state.schema || provider->migrate) ? provider : nullptr;
}

DeviceState DeviceCatalog::defaults(std::string_view type) const {
    const auto* provider = find(type);
    if (!provider) throw Error(ErrorCode::missing, "Instrument provider is unavailable");
    return provider_defaults(*provider);
}

DeviceState DeviceCatalog::effective(const DeviceState& original, Check check) const {
    const auto* provider = resolve(original);
    if (!provider) throw Error(ErrorCode::missing, "Instrument provider or state schema is unavailable: " + original.type);
    auto state = original.type.empty() ? defaults(provider->id) :
        original.schema == provider->schema ? original : provider->migrate(original);
    validate_device_state(state);
    if (state.type != provider->id || state.schema != provider->schema)
        throw Error(ErrorCode::invalid, "Invalid migrated device identity");
    for (const auto& entry : state.parameters) validate_parameter(parameter(state, entry.id), entry.value);
    for (const auto& entry : state.audio_bindings) audio_binding(state, entry.id);
    for (const auto& descriptor : provider->parameters)
        if (!provider->sparse_parameters && !device_value(state, descriptor.id)) {
            const auto position = std::ranges::lower_bound(state.parameters, descriptor.id, {}, &DeviceParameter::id);
            state.parameters.insert(position, {std::string(descriptor.id), descriptor.initial});
        }
    if (provider->validate && check == Check::complete) provider->validate(state);
    return state;
}

const ParameterDescriptor& DeviceCatalog::parameter(const DeviceState& state, std::string_view id) const {
    const auto* provider = resolve(state);
    if (!provider) throw Error(ErrorCode::missing, "Instrument provider or state schema is unavailable");
    const auto found = std::ranges::find(provider->parameters, id, &ParameterDescriptor::id);
    if (found == provider->parameters.end()) throw Error(ErrorCode::invalid, "Unknown instrument parameter");
    return *found;
}

const AudioBindingDescriptor& DeviceCatalog::audio_binding(const DeviceState& state, std::string_view id) const {
    const auto* provider = resolve(state);
    if (!provider) throw Error(ErrorCode::missing, "Instrument provider or state schema is unavailable");
    return provider_binding(*provider, id);
}

AudioAssetId bound_audio_asset(const DeviceState& state, std::string_view id) noexcept {
    const auto found = std::ranges::lower_bound(state.audio_bindings, id, {}, &DeviceAudioBinding::id);
    return found == state.audio_bindings.end() || found->id != id ? AudioAssetId{} : found->asset;
}

const ParameterValue* device_value(const DeviceState& state, std::string_view id) noexcept {
    const auto found = std::ranges::lower_bound(state.parameters, id, {}, &DeviceParameter::id);
    return found == state.parameters.end() || found->id != id ? nullptr : &found->value;
}

std::string device_label(const DeviceCatalog& catalog, const DeviceState& state) {
    if (const auto* provider = catalog.resolve(state)) return std::string(provider->name);
    if (audio_only(state)) return "Audio only";
    return state.type.empty() ? "No instrument available" : "Unavailable: " + state.type;
}

const DeviceOperation& provider_operation(const InstrumentProvider& provider, std::string_view id) {
    const auto found = std::ranges::find(provider.operations, id, &DeviceOperation::id);
    if (found == provider.operations.end()) throw Error(ErrorCode::invalid, "Unknown device operation");
    return *found;
}

std::vector<DeviceParameter> decode_operation_arguments(const DeviceOperation& operation, std::string_view encoded) {
    std::vector<DeviceParameter> given;
    if (encoded != "none") {
        for (;;) {
            const auto comma = encoded.find(',');
            const auto pair = encoded.substr(0, comma);
            const auto equals = pair.find('=');
            // Unknown and duplicate names are rejected below, which also bounds the count.
            if (equals == std::string_view::npos)
                throw Error(ErrorCode::format, "Expected none or comma-separated name=value operation arguments");
            const auto name = pair.substr(0, equals);
            const auto found = std::ranges::find(operation.arguments, name, &ParameterDescriptor::id);
            if (found == operation.arguments.end()) throw Error(ErrorCode::invalid, "Unknown operation argument");
            if (std::ranges::find(given, name, &DeviceParameter::id) != given.end())
                throw Error(ErrorCode::invalid, "Duplicate operation argument");
            const auto text = pair.substr(equals + 1);
            // A number without a type tag takes the kind of the argument.
            auto value = text.find(':') == std::string_view::npos ? resolve_quantity(*found, {number<double>(text), {}}) : decode_parameter(text);
            validate_parameter(*found, value);
            given.push_back({std::string(name), std::move(value)});
            if (comma == std::string_view::npos) break;
            encoded.remove_prefix(comma + 1);
        }
    }
    std::vector<DeviceParameter> arguments;
    for (const auto& descriptor : operation.arguments) {
        const auto supplied = std::ranges::find(given, descriptor.id, &DeviceParameter::id);
        arguments.push_back({std::string(descriptor.id), supplied == given.end() ? descriptor.initial : supplied->value});
    }
    return arguments;
}

std::string encode_operation_arguments(std::span<const DeviceParameter> arguments) {
    if (arguments.empty()) return "none";
    std::string text;
    for (const auto& argument : arguments) {
        if (!text.empty()) text += ',';
        text += argument.id + '=' + encode_parameter(argument.value);
    }
    return text;
}

DeviceState run_mutation(const InstrumentProvider& provider, const DeviceOperation& operation,
                         const DeviceOperationContext& context) {
    if (operation.kind != DeviceOperationKind::mutation) throw Error(ErrorCode::invalid, "This device operation is a query");
    auto state = operation.mutate(context);
    validate_device_state(state);
    if (state.type != provider.id || state.schema != provider.schema)
        throw Error(ErrorCode::invalid, "A device operation must keep the device identity");
    for (const auto& entry : state.parameters) validate_parameter(provider_parameter(provider, entry.id), entry.value);
    return state;
}

std::vector<DeviceParameter> run_query(const InstrumentProvider&, const DeviceOperation& operation,
                                       const DeviceOperationContext& context) {
    if (operation.kind != DeviceOperationKind::query) throw Error(ErrorCode::invalid, "This device operation is a mutation");
    auto results = operation.query(context);
    if (results.size() != operation.results.size()) throw Error(ErrorCode::invalid, "Device operation returned invalid results");
    for (std::size_t i = 0; i < results.size(); ++i) {
        if (results[i].id != operation.results[i].id) throw Error(ErrorCode::invalid, "Device operation returned invalid results");
        validate_parameter(operation.results[i], results[i].value);
    }
    return results;
}

}
