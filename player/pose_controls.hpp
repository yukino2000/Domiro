// SPDX-License-Identifier: MIT
#pragma once
#include "pose_assets.hpp"
#include "presentation.hpp"

namespace domiro::player {
class PlaybackScene;

struct PoseControlCommand {
    struct IkGoal { animation::Vec3 target, pole; };
    using Value = std::variant<animation::GraphParameter, std::optional<IkGoal>, std::optional<double>>;
    std::string instance, key;
    Value value;
};

// Preflight declarations against every prepared pose row for an occurrence.
inline void validate_pose_control(const PlaybackScene& scene, const PoseControlCommand& command);

namespace pose_control_detail {
inline const Json& field(const Json& row, std::string_view name) {
    static const Json absent;
    const auto found = row.find(name);
    return found != row.end() ? *found : absent;
}

inline bool scalar(const Json& value) {
    return value.is_number() && std::isfinite(value.get<double>());
}

inline bool triple(const Json& value) {
    return value.is_array() && value.size() == 3 && std::all_of(value.begin(), value.end(), scalar);
}

inline bool emits(const Json& node, std::string_view marker, unsigned depth = 0) {
    if (depth >= 64 || !node.is_object()) return false;
    const auto& op = field(node, "op");
    if (op == "emit") {
        const auto* declared = field(node, "marker").get_ptr<const std::string*>();
        return declared && *declared == marker;
    }
    if (op != "sequence" && op != "parallel") return false;
    const auto& children = field(node, "children");
    return children.is_array() && std::any_of(children.begin(), children.end(), [&](const Json& child) {
        return emits(child, marker, depth + 1);
    });
}
} // namespace pose_control_detail

class PoseControlBinding {
public:
    // Marker callback: no access to mutable scene state. Returned commands
    // own their inputs so the UI thread can apply them after the callback.
    std::optional<PoseControlCommand> project(const Json& args) const {
        using namespace pose_control_detail;
        if (first_.empty()) return command_; // a declared clear
        const auto& first = field(args, first_);
        auto command = command_;
        if (auto* parameter = std::get_if<animation::GraphParameter>(&command.value)) {
            if (std::holds_alternative<bool>(*parameter)) {
                if (!first.is_boolean()) return std::nullopt;
                *parameter = first.get<bool>();
            } else {
                if (!scalar(first)) return std::nullopt;
                *parameter = first.get<double>();
            }
        } else if (auto* morph = std::get_if<std::optional<double>>(&command.value)) {
            if (!scalar(first)) return std::nullopt;
            *morph = first.get<double>();
        } else {
            const auto& second = field(args, second_);
            if (!triple(first) || !triple(second)) return std::nullopt;
            std::get<std::optional<PoseControlCommand::IkGoal>>(command.value) = PoseControlCommand::IkGoal{
                {first[0].get<double>(),first[1].get<double>(),first[2].get<double>()},
                {second[0].get<double>(),second[1].get<double>(),second[2].get<double>()}
            };
        }
        return command;
    }

private:
    PoseControlBinding() = default;
    friend PoseControlBinding parse_pose_control(const Json&, const Json&, PlaybackScene&);
    PoseControlCommand command_;
    std::string first_, second_;
};

inline PoseControlBinding parse_pose_control(const Json& row, const Json& tool, PlaybackScene& scene) {
    using namespace pose_control_detail;
    const auto bounded = [&](const char* key, std::size_t limit) -> const std::string& {
        const auto* value = field(row, key).get_ptr<const std::string*>();
        check(value && !value->empty() && value->size() <= limit && value->find('\0') == std::string::npos,
              "invalid pose control name");
        return *value;
    };
    const auto& action = bounded("action", 128);
    const auto& marker = bounded("marker", 256);
    check(field(tool, "name") == action && emits(field(field(tool, "plan"), "root"), marker),
          "pose control requires the tool's declared marker");
    const auto& schema = field(tool, "inputSchema");
    const auto arg = [&](const char* name) -> const Json& {
        const auto& key = bounded(name, 128);
        const auto& required = field(schema, "required");
        const auto& prop = field(field(schema, "properties"), key);
        check(field(schema, "type") == "object" && prop.is_object() && required.is_array() &&
              std::find(required.begin(), required.end(), key) != required.end(),
              "pose control requires a declared required top-level input");
        return prop;
    };
    const auto numericTriple = [&](const char* name) {
        const auto& prop = arg(name);
        check(field(prop, "type") == "array" && field(field(prop, "items"), "type") == "number" &&
              field(prop, "minItems").is_number_integer() && field(prop, "minItems") == 3 &&
              field(prop, "maxItems").is_number_integer() && field(prop, "maxItems") == 3,
              "pose control IK inputs must declare numeric triples");
    };

    PoseControlBinding binding;
    binding.command_.instance = id(field(row, "instance"));
    const auto& op = field(row, "op");
    const bool clear = row.contains("clear");
    check(!clear || field(row, "clear") == true, "pose control clear must be true");
    if (op == "animation.parameter") {
        keys(row, {"action","marker","op","instance","parameter","valueFrom"});
        binding.command_.key = bounded("parameter", 128);
        const auto& type = field(arg("valueFrom"), "type");
        check(type == "boolean" || type == "number", "pose parameter requires a boolean or number input");
        binding.command_.value = type == "boolean" ? animation::GraphParameter{false} : animation::GraphParameter{0.0};
        binding.first_ = bounded("valueFrom", 128);
    } else if (op == "animation.ik") {
        if (clear) keys(row, {"action","marker","op","instance","ik","clear"});
        else keys(row, {"action","marker","op","instance","ik","targetFrom","poleFrom"});
        binding.command_.key = bounded("ik", 128);
        binding.command_.value = std::optional<PoseControlCommand::IkGoal>{};
        if (!clear) {
            numericTriple("targetFrom");
            numericTriple("poleFrom");
            binding.first_ = bounded("targetFrom", 128);
            binding.second_ = bounded("poleFrom", 128);
        }
    } else {
        check(op == "animation.morph", "unknown pose control operation");
        if (clear) keys(row, {"action","marker","op","instance","morph","clear"});
        else keys(row, {"action","marker","op","instance","morph","weightFrom"});
        binding.command_.key = bounded("morph", 128);
        binding.command_.value = std::optional<double>{};
        if (!clear) {
            check(field(arg("weightFrom"), "type") == "number", "pose morph requires a number input");
            binding.first_ = bounded("weightFrom", 128);
        }
    }
    validate_pose_control(scene, binding.command_);
    return binding;
}
} // namespace domiro::player
