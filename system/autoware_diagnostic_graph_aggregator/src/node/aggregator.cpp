// Copyright 2023 The Autoware Contributors
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "aggregator.hpp"

#include <yaml-cpp/yaml.h>

#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>

namespace autoware::diagnostic_graph_aggregator
{

AggregatorNode::AggregatorNode(const rclcpp::NodeOptions & options) : Node("aggregator", options)
{
  allow_override_ = declare_parameter<bool>("allow_override_for_debugging");
  use_driving_mode_mappings_ = declare_parameter<bool>("use_driving_mode_mappings");
  initializing_ = declare_parameter<bool>("initial_latch_suppression");

  // Load graph settings.
  {
    graph_file_ = declare_parameter<std::string>("graph_file");

    // Parse graph variables from YAML map format (e.g., "{key1: value1, key2: value2}").
    graph_vars_ = std::make_shared<VariablesMap>();
    const auto vars_text = declare_parameter<std::string>("graph_vars", "");
    if (!vars_text.empty()) {
      const auto vars_yaml = YAML::Load(vars_text);
      for (const auto & var : vars_yaml) {
        graph_vars_->emplace(var.first.as<std::string>(), var.second.as<std::string>());
      }
    }

    // Config topics to wait for. Launch XML passes "[/topic1, /topic2]" as a string array,
    // and the empty string as a string, so accept both types.
    rcl_interfaces::msg::ParameterDescriptor descriptor;
    descriptor.dynamic_typing = true;
    const auto configs =
      declare_parameter("graph_configs", rclcpp::ParameterValue(std::string()), descriptor);
    if (configs.get_type() == rclcpp::ParameterType::PARAMETER_STRING_ARRAY) {
      config_topics_ = configs.get<std::vector<std::string>>();
    } else if (!configs.get<std::string>().empty()) {
      config_topics_.push_back(configs.get<std::string>());
    }
  }

  // Init ros interface.
  {
    const auto qos_input = rclcpp::QoS(declare_parameter<int64_t>("input_qos_depth"));
    const auto qos_unknown = rclcpp::QoS(1);
    const auto qos_struct = rclcpp::QoS(1).transient_local();
    const auto qos_status = rclcpp::QoS(declare_parameter<int64_t>("graph_qos_depth"));
    const auto qos_config = rclcpp::QoS(1).transient_local();
    const auto callback = std::bind(&AggregatorNode::on_diag, this, std::placeholders::_1);
    sub_input_ = create_subscription<DiagnosticArray>("~/diagnostics", qos_input, callback);
    pub_struct_ = create_publisher<DiagGraphStruct>("~/struct", qos_struct);
    pub_status_ = create_publisher<DiagGraphStatus>("~/status", qos_status);
    pub_unknown_ = create_publisher<DiagnosticArray>("~/unknowns", qos_unknown);
    srv_reset_ = create_service<ResetDiagGraph>(
      "~/reset",
      std::bind(&AggregatorNode::on_reset, this, std::placeholders::_1, std::placeholders::_2));
    srv_set_initializing_ = create_service<SetInitializing>(
      "~/set_initializing",
      std::bind(
        &AggregatorNode::on_set_initializing, this, std::placeholders::_1, std::placeholders::_2));
    srv_set_override_ = create_service<SetOverride>(
      "~/set_override",
      std::bind(
        &AggregatorNode::on_set_override, this, std::placeholders::_1, std::placeholders::_2));

    for (const auto & topic : config_topics_) {
      const auto on_config = [this, topic](const ConfigText & msg) { this->on_config(topic, msg); };
      sub_configs_.push_back(create_subscription<ConfigText>(topic, qos_config, on_config));
    }

    const auto rate = rclcpp::Rate(declare_parameter<double>("rate"));
    timer_ = autoware::agnocast_wrapper::create_timer(
      this, get_clock(), rate.period(), [this]() { on_timer(); });
  }

  // Create the graph immediately if there are no configs to wait for.
  if (config_topics_.empty()) {
    create_graph();
  }
}

AggregatorNode::~AggregatorNode()
{
  // For unique_ptr members.
}

void AggregatorNode::create_graph()
{
  const auto stamp = now();

  // Init diagnostics graph.
  {
    std::ostringstream id;
    id << std::hex << stamp.nanoseconds();
    graph_ = std::make_unique<Graph>(graph_file_, id.str(), nullptr, graph_vars_, config_texts_);
    graph_->set_initializing(initializing_);
  }

  // Init plugins.
  if (use_driving_mode_mappings_) {
    driving_modes_ = std::make_unique<DrivingModeMapping>(*this, *graph_);
  }

  // Send structure topic once.
  {
    auto struct_msg = ALLOCATE_OUTPUT_MESSAGE_UNIQUE(pub_struct_);
    *struct_msg = graph_->create_struct_msg(stamp);
    pub_struct_->publish(std::move(struct_msg));
  }
  RCLCPP_INFO_STREAM(get_logger(), "Graph created with " << config_texts_.size() << " configs.");
}

void AggregatorNode::on_config(const std::string & topic, const ConfigText & msg)
{
  // The graph structure is fixed once created.
  if (graph_) {
    if (config_texts_.at(topic) != msg.data) {
      RCLCPP_WARN_STREAM(get_logger(), "Ignored config update after graph creation: " << topic);
    }
    return;
  }

  config_texts_[topic] = msg.data;
  RCLCPP_INFO_STREAM(get_logger(), "Config received: " << topic);

  for (const auto & name : config_topics_) {
    if (!config_texts_.count(name)) return;
  }
  create_graph();
}

void AggregatorNode::on_timer()
{
  // Wait for all configs.
  if (!graph_) {
    std::ostringstream ss;
    for (const auto & topic : config_topics_) {
      if (!config_texts_.count(topic)) ss << " " << topic;
    }
    RCLCPP_WARN_STREAM_THROTTLE(
      get_logger(), *get_clock(), 5000, "Waiting for configs:" << ss.str());
    return;
  }

  // Check timeout of diag units.
  const auto stamp = now();
  graph_->update(stamp);

  // Publish status.
  {
    auto status_msg = ALLOCATE_OUTPUT_MESSAGE_UNIQUE(pub_status_);
    *status_msg = graph_->create_status_msg(stamp);
    pub_status_->publish(std::move(status_msg));
  }
  {
    auto unknown_msg = ALLOCATE_OUTPUT_MESSAGE_UNIQUE(pub_unknown_);
    *unknown_msg = graph_->create_unknown_msg(stamp);
    pub_unknown_->publish(std::move(unknown_msg));
  }

  // Update plugins.
  if (driving_modes_) driving_modes_->update(stamp);
}

void AggregatorNode::on_diag(const DiagnosticArray & msg)
{
  if (!graph_) return;
  graph_->update(now(), msg);
}

void AggregatorNode::on_reset(
  AUTOWARE_SERVER_REQUEST_PTR(ResetDiagGraph),
  AUTOWARE_SERVER_RESPONSE_PTR(ResetDiagGraph) response)
{
  if (graph_) graph_->reset();
  response->status.success = true;
}

void AggregatorNode::on_set_initializing(
  AUTOWARE_SERVER_REQUEST_PTR(SetInitializing) request,
  AUTOWARE_SERVER_RESPONSE_PTR(SetInitializing) response)
{
  // Keep the flag to apply it when the graph is created.
  initializing_ = request->data;
  if (graph_) graph_->set_initializing(initializing_);
  response->success = true;
}

void AggregatorNode::on_set_override(
  AUTOWARE_SERVER_REQUEST_PTR(SetOverride) request,
  AUTOWARE_SERVER_RESPONSE_PTR(SetOverride) response)
{
  if (!allow_override_) {
    response->status.success = false;
    response->status.message = "override not allowed";
    return;
  }
  if (!graph_) {
    response->status.success = false;
    response->status.message = "graph not created";
    return;
  }
  if (request->level == SetOverride::Request::CLEAR) {
    const auto error = graph_->set_override(request->path, std::nullopt);
    response->status.success = error.empty();
    response->status.message = error;
    return;
  }
  if (request->level <= DiagnosticStatus::ERROR) {
    const auto error = graph_->set_override(request->path, request->level);
    response->status.success = error.empty();
    response->status.message = error;
    return;
  }
  response->status.success = false;
  response->status.message = "invalid level: " + std::to_string(request->level);
}

}  // namespace autoware::diagnostic_graph_aggregator

#include <rclcpp_components/register_node_macro.hpp>
RCLCPP_COMPONENTS_REGISTER_NODE(autoware::diagnostic_graph_aggregator::AggregatorNode)
