# autoware_mock_system

## Overview

This package provides dummy components that mock the Autoware system module for testing.
It allows other components and tools to be tested without launching the actual system nodes.

## Usage

```bash
ros2 run autoware_mock_system system_mock
```

To replace the actual system component in the planning simulator, launch it without the system component.

```bash
ros2 launch autoware_launch planning_simulator.launch.xml launch_system:=false ...
ros2 run autoware_mock_system system_mock
```

## In-process usage

```python
from autoware_mock_system import create_mock

mock = create_mock(plugins=[...]).start()
```

## Interfaces

The interfaces are defined in `autoware_mock_specs/specs/system.spec.yaml`.

## Default plugins

### OperationModePlugin

- Initial state: `mode = STOP`, `is_autoware_control_enabled = true`, `is_in_transition = false`.
- Mode availability: `stop` and `autonomous` are available, `local` and `remote` are not.
- `change_operation_mode` switches the mode immediately (no transition) and publishes the new state.
  An unknown mode returns failure.
- `change_autoware_control` switches `is_autoware_control_enabled` immediately and publishes the new state.

### Default declaration (`config/default.yaml`)

- Publishes the following topics with normal values periodically.

  | Topic                                                | Rate  | Value                                                      |
  | ---------------------------------------------------- | ----- | ---------------------------------------------------------- |
  | `/system/operation_mode/availability`                | 10 Hz | `stop`, `autonomous`, `emergency_stop`, `comfortable_stop` |
  | `/system/fail_safe/mrm_state`                        | 10 Hz | `state = NORMAL`, `behavior = NONE`                        |
  | `/system/driving_mode/info`                          | 1 Hz  | IDs of `autonomous`, `emergency_stop`, `comfortable_stop`  |
  | `/system/component_state_monitor/component/launch/*` | 10 Hz | `available = true`                                         |

- Switches the gates. The control command gate starts with the builtin emergency source,
  so the vehicle does not move without these calls.

  | Trigger                                                    | Call                                                  |
  | ---------------------------------------------------------- | ----------------------------------------------------- |
  | Startup                                                    | trajectory gate source `101` (main)                   |
  | Startup                                                    | control command gate source `11` (stop)               |
  | `change_operation_mode` STOP / AUTONOMOUS / LOCAL / REMOTE | control command gate source `11` / `12` / `13` / `14` |
  | `change_autoware_control` true / false                     | `/control/control_mode_request` AUTONOMOUS / MANUAL   |

- The other topics in the specification (e.g. `/system/emergency/control_cmd`, `/diagnostics_graph/*`)
  are not published by default. Add declarations or plugins in the test if needed.
