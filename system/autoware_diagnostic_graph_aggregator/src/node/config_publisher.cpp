// Copyright 2026 The Autoware Contributors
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

#include <rclcpp/rclcpp.hpp>

#include <std_msgs/msg/string.hpp>

#include <yaml-cpp/yaml.h>

#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace autoware::diagnostic_graph_aggregator
{

// Publish the graph config file as text so that the aggregator in another component can load it.
class ConfigPublisherNode : public rclcpp::Node
{
public:
  explicit ConfigPublisherNode(const rclcpp::NodeOptions & options)
  : Node("graph_config_publisher", options)
  {
    const auto path = declare_parameter<std::string>("graph_file");
    std::ifstream file(path);
    if (!file) {
      throw std::runtime_error("graph file not found: " + path);
    }
    std::ostringstream text;
    text << file.rdbuf();

    // The aggregator cannot resolve the file paths, so the file must be self-contained.
    const auto yaml = YAML::Load(text.str());
    if (yaml["files"]) {
      throw std::runtime_error("graph file must not include other files: " + path);
    }

    std_msgs::msg::String msg;
    msg.data = text.str();
    pub_ = create_publisher<std_msgs::msg::String>("~/config", rclcpp::QoS(1).transient_local());
    pub_->publish(msg);
  }

private:
  rclcpp::Publisher<std_msgs::msg::String>::SharedPtr pub_;
};

}  // namespace autoware::diagnostic_graph_aggregator

#include <rclcpp_components/register_node_macro.hpp>
RCLCPP_COMPONENTS_REGISTER_NODE(autoware::diagnostic_graph_aggregator::ConfigPublisherNode)
