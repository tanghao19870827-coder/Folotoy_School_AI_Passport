#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BADGE_PC_PACKET_SIZE 19
#define BADGE_PC_SAMPLES 60

typedef struct {
    uint8_t cpu, ram, gpu, disk;
    uint8_t vram;
    uint16_t ram_used, ram_total, vram_used, vram_total;
    uint16_t rx, tx;
    uint8_t cpu_history[BADGE_PC_SAMPLES];
    uint8_t ram_history[BADGE_PC_SAMPLES];
    uint8_t gpu_history[BADGE_PC_SAMPLES];
    uint8_t vram_history[BADGE_PC_SAMPLES];
    unsigned count;
    bool live;
} badge_pc_snapshot_t;
bool badge_pc_receive(const uint8_t *data, size_t size);
void badge_pc_disconnect(void);
void badge_pc_snapshot(badge_pc_snapshot_t *out);
