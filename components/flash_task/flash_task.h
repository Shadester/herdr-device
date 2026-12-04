// Flash writes (NVS, OTA state) must not run on a PSRAM-stack task (the SSH task, the QR decoder): the
// flash cache is disabled during a write and PSRAM-stack code would fault. Run the work on a
// short-lived internal-stack task and wait for it. NVS reads go through here too.
#pragma once

void flash_run(void (*fn)(void *), void *arg);
