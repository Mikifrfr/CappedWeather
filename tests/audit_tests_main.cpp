// Runner for the AUDIT_REPORT.md regression tests.
//
// Each lane owns one translation unit so the four verification workers can
// land tests without rewriting a shared 4,500-line test file. A unit returns
// non-zero when an assertion fails; the runner accumulates every unit's status
// so one failure does not hide the others.

#include <iostream>

int runAuditDecoderTests();
int runAuditVolumeTests();
int runAuditMeteorologyTests();

int main() {
    int failed = 0;
    struct Lane {
        const char* name;
        int (*run)();
    };
    const Lane lanes[] = {
        {"decoder", runAuditDecoderTests},
        {"volume", runAuditVolumeTests},
        {"meteorology", runAuditMeteorologyTests},
    };
    for (const auto& lane : lanes) {
        const int status = lane.run();
        if (status != 0) {
            std::cerr << "audit lane failed: " << lane.name << '\n';
            ++failed;
        }
    }
    if (failed != 0) {
        std::cerr << failed << " audit lane(s) failed\n";
        return 1;
    }
    std::cout << "audit regression tests passed\n";
    return 0;
}
