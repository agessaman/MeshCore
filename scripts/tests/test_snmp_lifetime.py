"""Exercise the real SNMP wrapper with a registration/lifetime probe, no ESP required."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class AgentLifetime(unittest.TestCase):
    def test_no_early_or_temporary_registration(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            (d / 'WiFiUdp.h').write_text(r"""
#pragma once
#include <cstdint>
#include <cstring>
struct WiFiUDP {};
""")
            (d / 'esp_heap_caps.h').write_text(r"""
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_SPIRAM 2
inline int heap_caps_get_free_size(int) { return 1024; }
struct { int getFreeHeap() {return 1;} int getMaxAllocHeap() {return 1;} } ESP;
struct Link { int rssi() const {return -60;} };
inline Link activeNetworkLink() { return {}; }
""")
            # The real library records `this` in a separate global list. Count the
            # attempts instead of depending on a particular linker order to crash.
            (d / 'SNMP_Agent.h').write_text(r"""
#pragma once
#include <cassert>
#include <string>
struct SNMPAgent {
    static unsigned constructed, attached, loops, handlers, binds;
    static SNMPAgent* registered;
    std::string community;
    explicit SNMPAgent(const char* name = "public") : community(name) {
        ++constructed;
        registered = this;
    }
    void setUDP(WiFiUDP*) { assert(this == registered); ++attached; begin(); }
    void begin() { ++binds; }
    void addIntegerHandler(const char*, int*) { ++handlers; }
    void addReadOnlyStaticStringHandler(const char*, const std::string&, bool) { ++handlers; }
    void sortHandlers() {}
    void loop() { assert(this == registered); ++loops; }
};
""")
            (d / 'main.cpp').write_text(r"""
#include "SNMPAgent.h"
#include <cstdio>
unsigned SNMPAgent::constructed, SNMPAgent::attached, SNMPAgent::loops,
         SNMPAgent::handlers, SNMPAgent::binds;
SNMPAgent* SNMPAgent::registered;
MeshSNMPAgent wrapper; // matches the global mesh owner in the firmware
int main() {
    if (SNMPAgent::constructed) {
        std::fprintf(stderr, "SNMP registered during global construction before begin()\n");
        return 1;
    }
    wrapper.loop();
    assert(!wrapper.isRunning() && !SNMPAgent::loops && !SNMPAgent::constructed);
    wrapper.setNodeName("test");
    wrapper.setFirmwareVersion("test");
    wrapper.begin("example");
    auto* registered = SNMPAgent::registered;
    assert(wrapper.isRunning() && registered && registered->community == "example");
    assert(SNMPAgent::handlers == 22);
    wrapper.begin("ignored");
    wrapper.loop();
    assert(SNMPAgent::registered == registered && SNMPAgent::constructed == 1);
    assert(SNMPAgent::attached == 1 && SNMPAgent::binds == 1);
    assert(SNMPAgent::loops == 1 && SNMPAgent::handlers == 22);
}
""")
            helpers = ROOT / 'src' / 'helpers'
            exe = d / 'lifetime'
            subprocess.run([os.environ.get('CXX', 'g++'), '-std=c++11', '-DWITH_SNMP=1',
                            '-I', str(d), '-I', str(helpers), str(helpers / 'SNMPAgent.cpp'),
                            str(d / 'main.cpp'), '-o', str(exe)], check=True)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == '__main__':
    unittest.main()
