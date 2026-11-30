"""Declarative behavior definition."""

import copy
import os
import time
from typing import Callable
from typing import Dict
from typing import List
from typing import Union

from builtin_interfaces.msg import Time
from rclpy.task import Future
from rosidl_runtime_py import set_message_fields
import yaml

from .plugin import MockPlugin

# Interval to check whether the service of a startup call is ready [s].
_WAIT_INTERVAL = 0.5

# Interval to send the request of a startup call again until it succeeds [s].
_RETRY_INTERVAL = 3.0


class Declaration(MockPlugin):
    """
    Behavior defined declaratively, used as a plugin.

    services:
      <name>:
        delay: <seconds>
        response: <fields of the response>
    diagnostics:
      <name>:
        level: OK | WARN | ERROR | STALE
        message: <message>
    publishers:
      <name>:
        rate: <hz>  # publish once at startup if omitted
        message: <fields of the message>
    calls:
      - client: <name>
        when: init  # or {service: <name>, request: <fields to match>}
        request: <fields of the request>

    The `stamp` and `header.stamp` fields of published messages and requests are set to the current
    time. A startup call is retried until it succeeds. A call triggered by a service is made once,
    only when the service succeeds and all the given request fields match.
    """

    def __init__(self, data: dict, name: str = "declaration"):
        self._name = name
        self._services = data.get("services") or {}
        self._diagnostics = data.get("diagnostics") or {}
        self._publishers = data.get("publishers") or {}
        self._calls = data.get("calls") or []
        self._timers = []
        for call in self._calls:
            when = call.get("when", "init")
            if when != "init" and not (isinstance(when, dict) and "service" in when):
                raise ValueError(f"invalid 'when' in {name}: {when}")

    @classmethod
    def load(cls, source: Union[dict, str]) -> "Declaration":
        if isinstance(source, dict):
            return cls(source)
        with open(source) as fp:
            return cls(yaml.safe_load(fp) or {}, os.path.basename(source))

    @property
    def plugin_name(self) -> str:
        return self._name

    def on_init(self, ctx) -> None:
        for name, item in self._diagnostics.items():
            ctx.set_diag(name, item.get("level", "OK"), item.get("message", ""))
        for name, item in self._publishers.items():
            self._start_publisher(ctx, name, item or {})
        for call in self._calls:
            if call.get("when", "init") == "init":
                self._start_call(ctx, call)

    def get_services(self) -> Dict[str, Callable]:
        return {name: self._service_handler(item or {}) for name, item in self._services.items()}

    def get_service_observers(self) -> Dict[str, List[Callable]]:
        observers: Dict[str, List[Callable]] = {}
        for call in self._calls:
            when = call.get("when", "init")
            if isinstance(when, dict):
                observers.setdefault(when["service"], []).append(self._observer(call, when))
        return observers

    def get_subscriptions(self) -> Dict[str, List[Callable]]:
        return {}

    def get_clients(self) -> List[str]:
        return sorted({call["client"] for call in self._calls})

    def get_publishes(self) -> List[str]:
        return list(self._publishers)

    def get_diagnostics(self) -> List[str]:
        return list(self._diagnostics)

    def _start_publisher(self, ctx, name: str, item: dict) -> None:
        fields = item.get("message") or {}
        rate = item.get("rate")

        def publish():
            msg = ctx.default_message(name)
            _set_fields(msg, fields)
            _set_stamp(msg, ctx.node)
            ctx.publish(name, msg)

        publish()
        if rate:
            timer = ctx.node.create_timer(1.0 / rate, publish, callback_group=ctx.node._mock_group)
            self._timers.append(timer)

    def _start_call(self, ctx, call: dict) -> None:
        """
        Call the service once it becomes ready, because the server may start later.

        The request is sent again until the service succeeds, because the server may not be
        able to accept it yet, and a request sent just after the service becomes ready may be lost.
        """
        client = ctx.client(call["client"])
        state = {"future": None, "sent": None}
        timer = None

        def check():
            future = state["future"]
            if future is not None and future.done() and _succeeded(future.result()):
                timer.cancel()
                ctx.node.destroy_timer(timer)
                return
            now = time.monotonic()
            if future is not None and now - state["sent"] < _RETRY_INTERVAL:
                return
            if client.service_is_ready():
                state["future"] = ctx.call(call["client"], _request(ctx, call))
                state["sent"] = now

        timer = ctx.node.create_timer(_WAIT_INTERVAL, check, callback_group=ctx.node._mock_group)

    @staticmethod
    def _observer(call: dict, when: dict) -> Callable:
        condition = when.get("request") or {}

        def observer(ctx, req, res):
            if not _succeeded(res):
                return
            if any(getattr(req, key) != value for key, value in condition.items()):
                return
            if not ctx.client(call["client"]).service_is_ready():
                ctx.node.get_logger().warn(f"service is not ready: {call['client']}")
                return
            ctx.call(call["client"], _request(ctx, call))

        return observer

    @staticmethod
    def _service_handler(item: dict) -> Callable:
        delay = item.get("delay", 0.0)
        response = item.get("response") or {}

        async def handler(ctx, req, res):
            if delay > 0:
                await _sleep(ctx.node, delay)
            _set_fields(res, response)
            return res

        return handler


def _request(ctx, call: dict):
    req = ctx.client(call["client"]).srv_type.Request()
    _set_fields(req, call.get("request") or {})
    _set_stamp(req, ctx.node)
    return req


def _set_fields(msg, fields: dict) -> None:
    # Copy the fields because set_message_fields converts the nested dictionaries in place.
    set_message_fields(msg, copy.deepcopy(fields))


def _set_stamp(msg, node) -> None:
    now = node.get_clock().now().to_msg()
    if isinstance(getattr(msg, "stamp", None), Time):
        msg.stamp = now
    header = getattr(msg, "header", None)
    if isinstance(getattr(header, "stamp", None), Time):
        header.stamp = now


def _succeeded(res) -> bool:
    status = getattr(res, "status", None)
    if status is not None and hasattr(status, "success"):
        return status.success
    return getattr(res, "success", True)


async def _sleep(node, seconds: float) -> None:
    future = Future(executor=node.executor)
    timer = None

    def callback():
        timer.cancel()
        node.destroy_timer(timer)
        future.set_result(None)

    timer = node.create_timer(seconds, callback, callback_group=node._mock_group)
    await future
