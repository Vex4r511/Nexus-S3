// Template for a NEXUS "firmware app". Build, copy .pio/build/app/firmware.bin to the SD card
// (give it a good name), then in NEXUS: SD Card > tap the file > RUN. RESET returns to NEXUS.
#include <Arduino.h>
#include <esp_ota_ops.h>

static void returnToNexusOnReset() {
  const esp_partition_t* nexus =
      esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr);
  if (nexus) esp_ota_set_boot_partition(nexus);
}

void setup() {
  returnToNexusOnReset();          // keep this first
  Serial.begin(115200);
}

void loop() {
  Serial.println("Hello from my app");
  delay(1000);
}
