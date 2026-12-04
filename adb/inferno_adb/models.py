from __future__ import annotations
from dataclasses import dataclass, field


@dataclass(frozen=True)
class Device:
    serial: str
    state: str                      # "device", "offline", "unauthorized", ...
    kind: str                       # "emulator" or "physical"
    details: dict[str, str] = field(default_factory=dict)  # product, model, ...

    @property
    def ready(self) -> bool:
        return self.state == "device"


@dataclass(frozen=True)
class DeviceInfo:
    serial: str
    api_level: int | None
    abis: list[str]
    kernel_arch: str                # uname -m
    page_size: int | None
    is_emulator: bool

    @property
    def supports_arm64(self) -> bool:
        return "arm64-v8a" in self.abis


@dataclass(frozen=True)
class RunResult:
    exit_code: int
    stdout: str
    stderr: str
