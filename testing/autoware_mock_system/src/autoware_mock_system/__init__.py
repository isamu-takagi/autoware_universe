import os

from ament_index_python.packages import get_package_share_directory
from autoware_mock_common import Declaration
from autoware_mock_common import MockNode

from .plugins.operation_mode import OperationModePlugin

SPEC = "system"
NODE_NAME = "system_mock"
PACKAGE_NAME = "autoware_mock_system"


def default_declaration_path() -> str:
    return os.path.join(get_package_share_directory(PACKAGE_NAME), "config", "default.yaml")


def default_plugins():
    return [OperationModePlugin(), Declaration.load(default_declaration_path())]


def create_mock(**kwargs) -> MockNode:
    """Create the system mock for in-process use."""
    kwargs.setdefault("node_name", NODE_NAME)
    return MockNode(spec=SPEC, default_plugins=default_plugins(), **kwargs)
