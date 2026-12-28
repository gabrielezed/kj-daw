#include "sounds.hpp"

#include <algorithm>

// All synthesized: settings only, no recordings. tests/unit/drum.cpp keeps the peaks of every family close together.
namespace kj::native::drumming {
namespace {

constexpr double low = 0, band = 1, high = 2, on = 1, gate = 1;

// Warm Classic: round and dry, long low kick, bright square-wave hats.
constexpr Setting warm_kick[]{{tone_pitch, 49}, {tone_sweep, 12}, {tone_sweep_time, 28}, {tone_decay, 900}, {tone_click, 30}, {drive, 3}, {level, -11.5}};
constexpr Setting warm_sub[]{{tone_pitch, 43.65}, {tone_sweep, 14}, {tone_sweep_time, 35}, {tone_decay, 2'600}, {tone_click, 20}, {drive, 6},
    {follow_keyboard, on}, {level, -15}};
constexpr Setting warm_snare[]{{tone_level, 75}, {tone_pitch, 178}, {tone_sweep, 4}, {tone_sweep_time, 15}, {tone_decay, 170}, {tone_second, 75},
    {tone_click, 20}, {noise_level, 80}, {noise_cutoff, 2'400}, {noise_decay, 230}, {level, -10.5}};
constexpr Setting warm_clap[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 100}, {noise_filter, band}, {noise_cutoff, 1'100}, {noise_resonance, 1.5},
    {noise_decay, 320}, {noise_bursts, 4}, {noise_spacing, 10.5}, {low_cut, 400}, {vary, 20}, {level, 1}};
constexpr Setting warm_rim[]{{tone_pitch, 480}, {tone_sweep, 5}, {tone_sweep_time, 4}, {tone_decay, 35}, {tone_second, 90}, {tone_ratio, 3.44},
    {tone_click, 45}, {drive, 6}, {low_cut, 300}, {level, -12}};
constexpr Setting warm_hat[]{{tone_level, 0}, {tone_click, 0}, {metal_level, 100}, {metal_decay, 75}, {metal_cutoff, 7'200}, {vary, 15}, {level, -9}};
constexpr Setting warm_open_hat[]{{tone_level, 0}, {tone_click, 0}, {metal_level, 100}, {metal_decay, 520}, {metal_cutoff, 7'000}, {vary, 15}, {level, -11}};
constexpr Setting warm_cowbell[]{{tone_pitch, 540}, {tone_sweep, 0}, {tone_decay, 340}, {tone_second, 90}, {tone_ratio, 1.481}, {tone_click, 20}, {drive, 14},
    {low_cut, 420}, {high_cut, 6'500}, {level, -22.5}};

// Punch Classic: a fast, hard sweep, a loud snare and denser hats.
constexpr Setting punch_kick[]{{tone_pitch, 48}, {tone_sweep, 30}, {tone_sweep_time, 60}, {tone_decay, 430}, {tone_click, 65}, {noise_level, 20},
    {noise_cutoff, 4'000}, {noise_decay, 12}, {drive, 7}, {level, -11}};
constexpr Setting punch_snare[]{{tone_level, 72}, {tone_pitch, 185}, {tone_sweep, 8}, {tone_sweep_time, 22}, {tone_decay, 140}, {tone_second, 80}, {tone_ratio, 1.6},
    {tone_click, 25}, {noise_level, 95}, {noise_cutoff, 1'800}, {noise_decay, 230}, {drive, 4}, {high_cut, 13'000}, {level, -9.5}};
constexpr Setting punch_clap[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 100}, {noise_filter, band}, {noise_cutoff, 1'350}, {noise_resonance, 1.1},
    {noise_decay, 380}, {noise_bursts, 4}, {noise_spacing, 11}, {drive, 6}, {low_cut, 450}, {vary, 20}, {level, -4}};
constexpr Setting punch_hat[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 40}, {noise_cutoff, 9'000}, {noise_decay, 50}, {metal_level, 95}, {metal_pitch, 8},
    {metal_decay, 65}, {metal_cutoff, 8'500}, {vary, 15}, {level, -8.5}};
constexpr Setting punch_open_hat[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 40}, {noise_cutoff, 9'000}, {noise_decay, 380}, {metal_level, 95}, {metal_pitch, 8},
    {metal_decay, 480}, {metal_cutoff, 8'200}, {vary, 15}, {level, -11.5}};
constexpr Setting punch_ride[]{{tone_level, 25}, {tone_pitch, 3'150}, {tone_sweep, 0}, {tone_decay, 900}, {tone_second, 80}, {tone_ratio, 1.51}, {tone_click, 0},
    {noise_level, 20}, {noise_cutoff, 8'000}, {noise_decay, 900}, {metal_level, 90}, {metal_pitch, 13}, {metal_decay, 1'700}, {metal_cutoff, 6'500}, {level, -16.5}};
constexpr Setting punch_crash[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 70}, {noise_cutoff, 5'000}, {noise_decay, 1'900}, {metal_level, 85}, {metal_pitch, 5},
    {metal_decay, 2'300}, {metal_cutoff, 4'200}, {vary, 20}, {level, -16}};
constexpr Setting punch_tom[]{{tone_pitch, 105}, {tone_sweep, 9}, {tone_sweep_time, 110}, {tone_decay, 420}, {tone_second, 30}, {tone_ratio, 1.5}, {tone_click, 30},
    {noise_level, 22}, {noise_filter, low}, {noise_cutoff, 3'500}, {noise_decay, 60}, {drive, 4}, {follow_keyboard, on}, {level, -14.5}};

// House: a tight kick with a clear pitch, a wide clap, soft shakers.
constexpr Setting house_kick[]{{tone_pitch, 51.9}, {tone_sweep, 33}, {tone_sweep_time, 42}, {tone_decay, 330}, {tone_click, 50}, {drive, 6}, {high_cut, 9'000}, {level, -10}};
constexpr Setting deep_kick[]{{tone_pitch, 46.2}, {tone_sweep, 22}, {tone_sweep_time, 70}, {tone_decay, 520}, {tone_click, 15}, {drive, 4}, {high_cut, 4'000}, {level, -10.5}};
constexpr Setting house_snare[]{{tone_level, 65}, {tone_pitch, 210}, {tone_sweep, 6}, {tone_sweep_time, 16}, {tone_decay, 110}, {tone_second, 60}, {tone_click, 20},
    {noise_level, 90}, {noise_filter, band}, {noise_cutoff, 4'200}, {noise_resonance, .6}, {noise_decay, 170}, {drive, 5}, {low_cut, 150}, {level, -6}};
constexpr Setting house_clap[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 100}, {noise_filter, band}, {noise_cutoff, 1'700}, {noise_resonance, .9},
    {noise_decay, 260}, {noise_bursts, 3}, {noise_spacing, 9}, {drive, 8}, {low_cut, 500}, {vary, 25}, {level, -7}};
constexpr Setting house_hat[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 65}, {noise_cutoff, 10'000}, {noise_decay, 45}, {metal_level, 70}, {metal_pitch, 14},
    {metal_decay, 40}, {metal_cutoff, 9'500}, {vary, 20}, {level, -7}};
constexpr Setting house_open_hat[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 70}, {noise_cutoff, 8'500}, {noise_decay, 300}, {metal_level, 80}, {metal_pitch, 11},
    {metal_decay, 330}, {metal_cutoff, 8'000}, {play, gate}, {release, 60}, {vary, 15}, {level, -12}};
constexpr Setting house_shaker[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 100}, {noise_filter, band}, {noise_cutoff, 7'500}, {noise_resonance, 1.4},
    {noise_decay, 85}, {noise_bursts, 2}, {noise_spacing, 24}, {low_cut, 2'000}, {velocity_tone, 30}, {vary, 40}, {level, -10.5}};
constexpr Setting house_stab_tom[]{{tone_pitch, 146.8}, {tone_sweep, 5}, {tone_sweep_time, 50}, {tone_decay, 260}, {tone_second, 45}, {tone_ratio, 2}, {tone_click, 25},
    {drive, 7}, {follow_keyboard, on}, {level, -14.5}};

// Techno: long rumble, dark metal, dry percussion.
constexpr Setting techno_kick[]{{tone_pitch, 46.2}, {tone_sweep, 38}, {tone_sweep_time, 48}, {tone_decay, 520}, {tone_click, 75}, {noise_level, 25}, {noise_cutoff, 3'000},
    {noise_decay, 14}, {drive, 14}, {high_cut, 8'000}, {level, -14.5}};
constexpr Setting techno_rumble[]{{tone_pitch, 41.2}, {tone_sweep, 7}, {tone_sweep_time, 180}, {tone_decay, 1'400}, {tone_second, 25}, {tone_ratio, 1.98}, {tone_click, 0},
    {noise_level, 55}, {noise_filter, low}, {noise_cutoff, 140}, {noise_resonance, 1.6}, {noise_decay, 1'100}, {drive, 18}, {high_cut, 260}, {level, -20.5}};
constexpr Setting techno_snare[]{{tone_level, 60}, {tone_pitch, 165}, {tone_sweep, 12}, {tone_sweep_time, 25}, {tone_decay, 120}, {tone_second, 60}, {tone_ratio, 2.3},
    {noise_level, 100}, {noise_filter, band}, {noise_cutoff, 2'600}, {noise_resonance, .8}, {noise_decay, 210}, {drive, 14}, {high_cut, 9'000}, {level, -12.5}};
constexpr Setting techno_clap[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 100}, {noise_filter, band}, {noise_cutoff, 950}, {noise_resonance, 2.2},
    {noise_decay, 240}, {noise_bursts, 5}, {noise_spacing, 7.5}, {drive, 14}, {low_cut, 350}, {high_cut, 8'000}, {vary, 20}, {level, -7}};
constexpr Setting techno_hat[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 45}, {noise_cutoff, 7'000}, {noise_decay, 35}, {metal_level, 100}, {metal_pitch, -3},
    {metal_decay, 55}, {metal_cutoff, 7'800}, {drive, 8}, {vary, 20}, {level, -7.5}};
constexpr Setting techno_open_hat[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 60}, {noise_cutoff, 6'500}, {noise_decay, 260}, {metal_level, 100}, {metal_pitch, -3},
    {metal_decay, 300}, {metal_cutoff, 6'800}, {drive, 9}, {play, gate}, {release, 70}, {vary, 15}, {level, -12.5}};
constexpr Setting techno_ride[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 45}, {noise_cutoff, 7'000}, {noise_decay, 420}, {metal_level, 100}, {metal_pitch, 19},
    {metal_decay, 900}, {metal_cutoff, 5'200}, {drive, 7}, {vary, 15}, {level, -19}};
constexpr Setting techno_blip[]{{tone_pitch, 620}, {tone_sweep, -14}, {tone_sweep_time, 35}, {tone_decay, 90}, {tone_second, 65}, {tone_ratio, 2.76}, {tone_click, 30},
    {drive, 10}, {low_cut, 250}, {velocity_tone, 40}, {follow_keyboard, on}, {level, -16}};

// Hardcore: distortion makes the note. Follows the keys, for kick melodies.
constexpr Setting hardcore_kick[]{{tone_pitch, 49}, {tone_sweep, 44}, {tone_sweep_time, 95}, {tone_decay, 620}, {tone_click, 80}, {drive, 29}, {high_cut, 11'000},
    {follow_keyboard, on}, {level, -19}};
constexpr Setting hardcore_long_kick[]{{tone_pitch, 55}, {tone_sweep, 52}, {tone_sweep_time, 170}, {tone_decay, 1'300}, {tone_second, 22}, {tone_ratio, 2.01}, {tone_click, 80},
    {drive, 36}, {low_cut, 45}, {high_cut, 7'500}, {follow_keyboard, on}, {level, -22.5}};
constexpr Setting hardcore_hollow_kick[]{{tone_pitch, 58.3}, {tone_sweep, 36}, {tone_sweep_time, 130}, {tone_decay, 700}, {tone_second, 70}, {tone_ratio, 3}, {tone_click, 60},
    {noise_level, 30}, {noise_filter, band}, {noise_cutoff, 1'200}, {noise_resonance, 2}, {noise_decay, 260}, {drive, 30}, {low_cut, 60}, {high_cut, 9'000},
    {follow_keyboard, on}, {level, -20}};
constexpr Setting hardcore_snare[]{{tone_level, 90}, {tone_pitch, 220}, {tone_sweep, 16}, {tone_sweep_time, 30}, {tone_decay, 170}, {tone_second, 70}, {noise_level, 100},
    {noise_cutoff, 1'300}, {noise_decay, 230}, {drive, 21}, {high_cut, 12'000}, {level, -17}};
constexpr Setting hardcore_clap[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 100}, {noise_filter, band}, {noise_cutoff, 1'500}, {noise_resonance, 1.2}, {noise_decay, 300},
    {noise_bursts, 4}, {noise_spacing, 9}, {drive, 20}, {low_cut, 500}, {vary, 20}, {level, -16.5}};
constexpr Setting hardcore_hat[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 80}, {noise_cutoff, 8'000}, {noise_decay, 50}, {metal_level, 90}, {metal_pitch, 10},
    {metal_decay, 45}, {metal_cutoff, 8'000}, {drive, 12}, {vary, 15}, {level, -14.5}};
constexpr Setting hardcore_open_hat[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 90}, {noise_cutoff, 7'000}, {noise_decay, 260}, {metal_level, 100}, {metal_pitch, 10},
    {metal_decay, 240}, {metal_cutoff, 7'000}, {drive, 14}, {vary, 15}, {level, -19.5}};
constexpr Setting hardcore_crash[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 90}, {noise_cutoff, 4'000}, {noise_decay, 2'200}, {metal_level, 90}, {metal_pitch, 7},
    {metal_decay, 2'000}, {metal_cutoff, 4'000}, {drive, 10}, {vary, 20}, {level, -20.5}};

// Breakcore: short, bright and nervous, made to be cut into fast rolls.
constexpr Setting break_kick[]{{tone_pitch, 62}, {tone_sweep, 26}, {tone_sweep_time, 32}, {tone_decay, 210}, {tone_click, 60}, {noise_level, 40}, {noise_filter, band},
    {noise_cutoff, 1'800}, {noise_resonance, .6}, {noise_decay, 55}, {drive, 12}, {vary, 25}, {level, -12}};
constexpr Setting break_snare[]{{tone_level, 80}, {tone_pitch, 238}, {tone_sweep, 7}, {tone_sweep_time, 14}, {tone_decay, 130}, {tone_second, 75}, {tone_ratio, 1.72},
    {tone_click, 45}, {noise_level, 95}, {noise_filter, band}, {noise_cutoff, 5'200}, {noise_resonance, .55}, {noise_decay, 190}, {drive, 11}, {low_cut, 140},
    {velocity_tone, 30}, {vary, 35}, {level, -12.5}};
constexpr Setting break_tight_snare[]{{tone_level, 85}, {tone_pitch, 330}, {tone_sweep, 9}, {tone_sweep_time, 10}, {tone_decay, 70}, {tone_second, 70}, {tone_click, 50},
    {noise_level, 90}, {noise_cutoff, 3'000}, {noise_decay, 75}, {drive, 14}, {low_cut, 200}, {velocity_tone, 30}, {vary, 35}, {level, -12}};
constexpr Setting break_ghost[]{{tone_level, 60}, {tone_pitch, 215}, {tone_sweep, 3}, {tone_decay, 60}, {tone_second, 60}, {noise_level, 80}, {noise_filter, band},
    {noise_cutoff, 3'200}, {noise_resonance, .6}, {noise_decay, 65}, {low_cut, 180}, {high_cut, 7'500}, {velocity_tone, 50}, {vary, 50}, {level, -5}};
constexpr Setting break_hat[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 80}, {noise_cutoff, 9'500}, {noise_decay, 38}, {metal_level, 60}, {metal_pitch, 17},
    {metal_decay, 30}, {metal_cutoff, 8'500}, {velocity_tone, 25}, {vary, 45}, {level, -7}};
constexpr Setting break_open_hat[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 85}, {noise_cutoff, 7'500}, {noise_decay, 210}, {metal_level, 65}, {metal_pitch, 17},
    {metal_decay, 230}, {metal_cutoff, 7'500}, {play, gate}, {release, 45}, {vary, 35}, {level, -13.5}};
constexpr Setting break_ride[]{{tone_level, 22}, {tone_pitch, 2'650}, {tone_sweep, 0}, {tone_decay, 420}, {tone_second, 70}, {tone_ratio, 1.73}, {tone_click, 30}, {noise_level, 45},
    {noise_cutoff, 7'000}, {noise_decay, 380}, {metal_level, 80}, {metal_pitch, 22}, {metal_decay, 650}, {metal_cutoff, 6'000}, {vary, 35}, {level, -14}};
constexpr Setting break_zap[]{{tone_pitch, 90}, {tone_sweep, 66}, {tone_sweep_time, 120}, {tone_decay, 170}, {tone_click, 0}, {drive, 12}, {low_cut, 90}, {follow_keyboard, on}, {level, -19.5}};

// Industrial: struck metal, noise and heavy saturation.
constexpr Setting industrial_kick[]{{tone_pitch, 44}, {tone_sweep, 40}, {tone_sweep_time, 70}, {tone_decay, 460}, {tone_click, 90}, {noise_level, 60}, {noise_filter, band},
    {noise_cutoff, 700}, {noise_resonance, 1.2}, {noise_decay, 120}, {drive, 24}, {high_cut, 7'000}, {level, -16.5}};
constexpr Setting industrial_slam[]{{tone_level, 90}, {tone_pitch, 120}, {tone_sweep, 19}, {tone_sweep_time, 40}, {tone_decay, 260}, {tone_second, 80}, {tone_ratio, 2.71},
    {noise_level, 100}, {noise_filter, low}, {noise_cutoff, 4'500}, {noise_decay, 380}, {metal_level, 55}, {metal_pitch, -7}, {metal_decay, 300}, {metal_cutoff, 900},
    {drive, 22}, {low_cut, 80}, {high_cut, 8'500}, {level, -19}};
constexpr Setting industrial_anvil[]{{tone_level, 80}, {tone_pitch, 430}, {tone_sweep, -9}, {tone_sweep_time, 80}, {tone_decay, 420}, {tone_second, 100}, {tone_ratio, 1.47},
    {metal_level, 80}, {metal_pitch, 17}, {metal_decay, 700}, {metal_cutoff, 2'500}, {drive, 12}, {low_cut, 250}, {level, -23}};
constexpr Setting industrial_pipe[]{{tone_level, 90}, {tone_pitch, 268}, {tone_sweep, 1}, {tone_sweep_time, 25}, {tone_decay, 1'100}, {tone_second, 85}, {tone_ratio, 2.76},
    {noise_level, 30}, {noise_filter, band}, {noise_cutoff, 3'000}, {noise_decay, 25}, {metal_level, 35}, {metal_pitch, 9}, {metal_decay, 260}, {metal_cutoff, 3'000},
    {drive, 9}, {low_cut, 180}, {follow_keyboard, on}, {level, -23}};
constexpr Setting industrial_plate[]{{tone_level, 0}, {tone_click, 40}, {noise_level, 55}, {noise_filter, band}, {noise_cutoff, 2'200}, {noise_resonance, 3}, {noise_decay, 700},
    {metal_level, 100}, {metal_pitch, -12}, {metal_decay, 1'300}, {metal_cutoff, 1'400}, {drive, 16}, {level, -26.5}};
constexpr Setting industrial_steam[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 100}, {noise_filter, band}, {noise_cutoff, 6'000}, {noise_resonance, .7}, {noise_decay, 420},
    {noise_bursts, 2}, {noise_spacing, 38}, {drive, 10}, {low_cut, 900}, {play, gate}, {release, 90}, {vary, 25}, {level, -20.5}};
constexpr Setting industrial_hat[]{{tone_level, 0}, {tone_click, 30}, {noise_level, 50}, {noise_filter, band}, {noise_cutoff, 5'200}, {noise_resonance, 3}, {noise_decay, 45},
    {metal_level, 100}, {metal_pitch, 27}, {metal_decay, 60}, {metal_cutoff, 4'500}, {drive, 15}, {vary, 30}, {level, -20.5}};
constexpr Setting industrial_rattle[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 80}, {noise_filter, band}, {noise_cutoff, 3'600}, {noise_resonance, 4}, {noise_decay, 90},
    {noise_bursts, 7}, {noise_spacing, 17}, {metal_level, 50}, {metal_pitch, 12}, {metal_decay, 170}, {metal_cutoff, 5'000}, {drive, 10}, {vary, 50}, {level, -9.5}};

// Percussion: small tuned and shaken sounds that sit between the drums.
constexpr Setting low_conga[]{{tone_pitch, 196}, {tone_sweep, 3}, {tone_sweep_time, 35}, {tone_decay, 330}, {tone_second, 32}, {tone_ratio, 1.94}, {tone_click, 35},
    {noise_level, 20}, {noise_filter, band}, {noise_cutoff, 1'500}, {noise_decay, 25}, {velocity_tone, 35}, {vary, 25}, {follow_keyboard, on}, {level, -16.5}};
constexpr Setting high_bongo[]{{tone_pitch, 392}, {tone_sweep, 4}, {tone_sweep_time, 18}, {tone_decay, 170}, {tone_second, 35}, {tone_ratio, 1.78}, {tone_click, 45},
    {noise_level, 22}, {noise_filter, band}, {noise_cutoff, 2'800}, {noise_decay, 18}, {velocity_tone, 35}, {vary, 25}, {follow_keyboard, on}, {level, -15}};
constexpr Setting round_tom[]{{tone_pitch, 87.3}, {tone_sweep, 7}, {tone_sweep_time, 130}, {tone_decay, 620}, {tone_second, 38}, {tone_ratio, 1.59}, {tone_click, 25},
    {noise_level, 28}, {noise_filter, low}, {noise_cutoff, 1'500}, {noise_decay, 70}, {vary, 15}, {follow_keyboard, on}, {level, -15}};
constexpr Setting claves[]{{tone_pitch, 2'490}, {tone_sweep, 0}, {tone_decay, 65}, {tone_second, 15}, {tone_ratio, 2.6}, {tone_click, 10}, {low_cut, 900}, {vary, 10}, {level, -14.5}};
constexpr Setting wood_block[]{{tone_pitch, 815}, {tone_sweep, 2}, {tone_sweep_time, 8}, {tone_decay, 95}, {tone_second, 60}, {tone_ratio, 1.52}, {tone_click, 45},
    {low_cut, 350}, {vary, 15}, {follow_keyboard, on}, {level, -13.5}};
constexpr Setting maracas[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 100}, {noise_cutoff, 6'500}, {noise_resonance, 1.2}, {noise_decay, 48}, {velocity_tone, 30}, {vary, 45}, {level, -11.5}};
constexpr Setting tambourine[]{{tone_level, 0}, {tone_click, 0}, {noise_level, 60}, {noise_cutoff, 8'000}, {noise_resonance, 2.5}, {noise_decay, 130}, {noise_bursts, 3},
    {noise_spacing, 13}, {metal_level, 60}, {metal_pitch, 29}, {metal_decay, 210}, {metal_cutoff, 7'500}, {vary, 40}, {level, -12}};
constexpr Setting triangle[]{{tone_level, 70}, {tone_pitch, 4'150}, {tone_sweep, 0}, {tone_decay, 2'600}, {tone_second, 60}, {tone_ratio, 1.61}, {tone_click, 30}, {metal_level, 25},
    {metal_pitch, 33}, {metal_decay, 500}, {metal_cutoff, 6'000}, {play, gate}, {release, 700}, {level, -21.5}};

constexpr Sound warm_sounds[]{{"Warm Kick", warm_kick}, {"Warm Sub", warm_sub}, {"Warm Snare", warm_snare}, {"Warm Clap", warm_clap}, {"Warm Rim", warm_rim},
    {"Warm Hat", warm_hat}, {"Warm Open Hat", warm_open_hat}, {"Warm Cowbell", warm_cowbell}};
constexpr Sound punch_sounds[]{{"Punch Kick", punch_kick}, {"Punch Snare", punch_snare}, {"Punch Clap", punch_clap}, {"Punch Tom", punch_tom},
    {"Punch Hat", punch_hat}, {"Punch Open Hat", punch_open_hat}, {"Punch Ride", punch_ride}, {"Punch Crash", punch_crash}};
constexpr Sound house_sounds[]{{"House Kick", house_kick}, {"House Deep Kick", deep_kick}, {"House Snare", house_snare}, {"House Clap", house_clap},
    {"House Hat", house_hat}, {"House Open Hat", house_open_hat}, {"House Shaker", house_shaker}, {"House Tom", house_stab_tom}};
constexpr Sound techno_sounds[]{{"Techno Kick", techno_kick}, {"Techno Rumble", techno_rumble}, {"Techno Snare", techno_snare}, {"Techno Clap", techno_clap},
    {"Techno Hat", techno_hat}, {"Techno Open Hat", techno_open_hat}, {"Techno Ride", techno_ride}, {"Techno Blip", techno_blip}};
constexpr Sound hardcore_sounds[]{{"Hardcore Kick", hardcore_kick}, {"Hardcore Long Kick", hardcore_long_kick}, {"Hardcore Hollow Kick", hardcore_hollow_kick},
    {"Hardcore Snare", hardcore_snare}, {"Hardcore Clap", hardcore_clap}, {"Hardcore Hat", hardcore_hat}, {"Hardcore Open Hat", hardcore_open_hat},
    {"Hardcore Crash", hardcore_crash}};
constexpr Sound break_sounds[]{{"Breakcore Kick", break_kick}, {"Breakcore Snare", break_snare}, {"Breakcore Tight Snare", break_tight_snare}, {"Breakcore Ghost", break_ghost},
    {"Breakcore Hat", break_hat}, {"Breakcore Open Hat", break_open_hat}, {"Breakcore Ride", break_ride}, {"Breakcore Zap", break_zap}};
constexpr Sound industrial_sounds[]{{"Industrial Kick", industrial_kick}, {"Industrial Slam", industrial_slam}, {"Industrial Anvil", industrial_anvil},
    {"Industrial Pipe", industrial_pipe}, {"Industrial Plate", industrial_plate}, {"Industrial Steam", industrial_steam}, {"Industrial Hat", industrial_hat},
    {"Industrial Rattle", industrial_rattle}};
constexpr Sound percussion_sounds[]{{"Low Conga", low_conga}, {"High Bongo", high_bongo}, {"Round Tom", round_tom}, {"Claves", claves}, {"Wood Block", wood_block},
    {"Maracas", maracas}, {"Tambourine", tambourine}, {"Triangle", triangle}};

constexpr Family every_family[]{{"Warm Classic", warm_sounds}, {"Punch Classic", punch_sounds}, {"House", house_sounds}, {"Techno", techno_sounds},
    {"Hardcore", hardcore_sounds}, {"Breakcore", break_sounds}, {"Industrial", industrial_sounds}, {"Percussion", percussion_sounds}};

constexpr std::size_t sound_count = [] {
    std::size_t total = 0;
    for (const auto& family : every_family) total += family.sounds.size();
    return total;
}();
constexpr auto sound_choices = [] {
    std::array<ParameterChoice, sound_count> choices{};
    std::size_t next = 0;
    for (std::size_t f = 0; f < std::size(every_family); ++f)
        for (std::size_t s = 0; s < every_family[f].sounds.size(); ++s)
            choices[next++] = {static_cast<std::int32_t>(f * family_size + s), every_family[f].sounds[s].name, every_family[f].name};
    return choices;
}();
constexpr ParameterDescriptor load_arguments[]{
    {"sound", "Sound", "", ParameterKind::choice, 0, static_cast<double>(sound_choices.back().value), 1, std::int32_t{0}, sound_choices, {}, {}, "Factory sound to load"}};

} // namespace

std::span<const Family> families() noexcept { return every_family; }

DeviceState with_sound(const DeviceState& base, const Sound& sound) {
    auto next = base;
    next.parameters.clear();
    for (const auto& descriptor : parameters) next.parameters.push_back({std::string(descriptor.id), descriptor.initial});
    for (const auto& [id, value] : sound.settings) next.parameters[id].value = value_of(id, value);
    std::ranges::sort(next.parameters, {}, &DeviceParameter::id);
    return next;
}
std::span<const ParameterDescriptor> load_sound_arguments() noexcept { return load_arguments; }
DeviceState load_sound(const DeviceOperationContext& context) {
    const auto number = static_cast<std::size_t>(std::get<std::int32_t>(context.arguments.front().value));
    return with_sound(context.state, every_family[number / family_size].sounds[number % family_size]);
}

} // namespace kj::native::drumming
