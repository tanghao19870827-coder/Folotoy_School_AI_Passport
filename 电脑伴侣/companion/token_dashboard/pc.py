"""Read local PC performance and send compact samples to Campus Badge."""
import asyncio
import csv
import os
import shutil
import struct
import subprocess
import time
from pathlib import Path

PC_RX = 'f2d00004-7a43-4d65-a749-b0249cbb1001'
MIB = 1024 * 1024


def percent(value):
    return max(0, min(100, round(value)))


def bounded(value):
    return max(0, min(65535, int(value)))


def encode_pc(cpu, ram, gpu, disk, used, total, vram_used, vram_total, rx, tx):
    return struct.pack('<2sBBBBB6H', b'PC', 1, percent(cpu), percent(ram),
                       255 if gpu is None else percent(gpu),
                       255 if disk is None else percent(disk),
                       *(bounded(v) for v in (used, total, vram_used, vram_total, rx, tx)))


class Monitor:
    def __init__(self):
        import psutil
        self.ps = psutil
        self.nvidia = shutil.which('nvidia-smi')
        self.win_proxy = shutil.which('powershell.exe') if os.name == 'nt' else None
        self.gpu = (None, 65535, 0)
        self.last_net = None
        self.gpu_time = 0

    def read_gpu(self):
        options = {'capture_output': True, 'text': True, 'timeout': 3, 'check': True}
        if os.name == 'nt':
            options['creationflags'] = subprocess.CREATE_NO_WINDOW
        if self.nvidia:
            try:
                result = subprocess.run([self.nvidia, '--query-gpu=utilization.gpu,memory.used,memory.total',
                                         '--format=csv,noheader,nounits'], **options)
                row = next(csv.reader(result.stdout.splitlines()))
                return tuple(int(v.strip()) for v in row[:3])
            except (OSError, subprocess.SubprocessError, StopIteration, ValueError):
                pass
        if self.win_proxy:
            try:
                result = subprocess.run([self.win_proxy, '-NoProfile', '-NonInteractive', '-Command',
                    '$engine = @(Get-CimInstance Win32_PerfFormattedData_GPUPerformanceCounters_GPUEngine -ErrorAction SilentlyContinue); '
                    '$util = ($engine | Measure-Object -Property UtilizationPercentage -Maximum).Maximum; '
                    '$mem = @(Get-CimInstance Win32_PerfFormattedData_GPUPerformanceCounters_GPUAdapterMemory -ErrorAction SilentlyContinue); '
                    '$used = ($mem | Measure-Object -Property DedicatedUsage -Sum).Sum; '
                    'if ($null -eq $util) { $util = -1 }; if ($null -eq $used) { $used = -1 }; '
                    'Write-Output ("{0},{1}" -f [int]$util, [long]$used)' ], **options)
                usage, dedicated = map(int, result.stdout.strip().split(','))
                return (usage if usage >= 0 else None,
                        min(65534, dedicated // MIB) if dedicated >= 0 else 65535, 0)
            except (OSError, subprocess.SubprocessError, ValueError):
                pass
        return None, 65535, 0

    def sample(self):
        now = time.monotonic()
        if now - self.gpu_time >= 6:
            self.gpu = self.read_gpu()
            self.gpu_time = now
        cpu = self.ps.cpu_percent(interval=.12)
        memory = self.ps.virtual_memory()
        try:
            disk = self.ps.disk_usage(Path.home().anchor or '/').percent
        except OSError:
            disk = None
        net = self.ps.net_io_counters()
        rx = tx = 0
        now = time.monotonic()
        if net is not None:
            if self.last_net is not None:
                previous, at = self.last_net
                seconds = max(.1, now - at)
                rx = (net.bytes_recv - previous.bytes_recv) / 1024 / seconds
                tx = (net.bytes_sent - previous.bytes_sent) / 1024 / seconds
            self.last_net = net, now
        gpu, vram_used, vram_total = self.gpu
        return encode_pc(cpu, memory.percent, gpu, disk, (memory.total - memory.available) / MIB,
                         memory.total / MIB, vram_used, vram_total, rx, tx)


async def stream_pc(client, lock, monitor):
    while client.is_connected:
        sample = await asyncio.to_thread(monitor.sample)
        async with lock:
            await client.write_gatt_char(PC_RX, sample, response=True)
        await asyncio.sleep(2)
