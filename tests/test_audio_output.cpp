#include "app/audio_output.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++gFailures;
    }
}

void testChannelOptions() {
    const auto opts2 = pg::audio::buildChannelOptions(2);
    check(opts2.size() == 3, "2-ch device should offer 1/2 (stereo), 1 (mono), 2 (mono)");
    check(opts2[0].label == "1/2 (stereo)" && opts2[0].mode == pg::audio::ChannelMode::StereoPair && opts2[0].startChannel == 0,
          "First 2-ch option should be 1/2 (stereo)");
    check(opts2[1].label == "1 (mono)" && opts2[1].mode == pg::audio::ChannelMode::Mono && opts2[1].startChannel == 0,
          "Second 2-ch option should be 1 (mono)");
    check(opts2[2].label == "2 (mono)" && opts2[2].mode == pg::audio::ChannelMode::Mono && opts2[2].startChannel == 1,
          "Third 2-ch option should be 2 (mono)");

    const auto opts4 = pg::audio::buildChannelOptions(4);
    check(opts4.size() == 6, "4-ch device should offer 1/2, 3/4 stereo + 4 mono options");
    check(opts4[1].label == "3/4 (stereo)" && opts4[1].startChannel == 2,
          "Second 4-ch option should be 3/4 (stereo)");

    const auto opts1 = pg::audio::buildChannelOptions(1);
    check(opts1.size() == 1 && opts1[0].label == "1 (mono)", "1-ch device should offer 1 (mono)");
}

void testFrameRouting() {
    // 4-channel float32 stereo pair 3/4
    float fbuf[4] = {9.0f, 9.0f, 9.0f, 9.0f};
    pg::audio::writeRoutedFrame(fbuf, 0, 4, pg::audio::SampleFormat::Float32,
                                pg::audio::ChannelMode::StereoPair, 2, 0.5f, -0.25f);
    check(std::abs(fbuf[0]) < 1e-6f && std::abs(fbuf[1]) < 1e-6f, "Unselected channels 1/2 must be silent");
    check(std::abs(fbuf[2] - 0.5f) < 1e-6f && std::abs(fbuf[3] + 0.25f) < 1e-6f, "Channels 3/4 must receive L/R");

    // 2-channel float32 mono on channel 2 (index 1)
    float mbuf[2] = {9.0f, 9.0f};
    pg::audio::writeRoutedFrame(mbuf, 0, 2, pg::audio::SampleFormat::Float32,
                                pg::audio::ChannelMode::Mono, 1, 0.8f, 0.2f);
    check(std::abs(mbuf[0]) < 1e-6f && std::abs(mbuf[1] - 0.5f) < 1e-6f, "Mono channel 2 should receive 0.5*(L+R)");

    // 2-channel int16 stereo pair 1/2
    int16_t ibuf[2] = {0, 0};
    pg::audio::writeRoutedFrame(ibuf, 0, 2, pg::audio::SampleFormat::Int16,
                                pg::audio::ChannelMode::StereoPair, 0, 1.0f, -1.0f);
    check(ibuf[0] == 32767 && ibuf[1] == -32767, "Int16 stereo full-scale mapping");

    // 2-channel int32 stereo pair 1/2
    int32_t i32buf[2] = {0, 0};
    pg::audio::writeRoutedFrame(i32buf, 0, 2, pg::audio::SampleFormat::Int32,
                                pg::audio::ChannelMode::StereoPair, 0, 0.5f, -0.5f);
    check(i32buf[0] > 1070000000 && i32buf[1] < -1070000000, "Int32 stereo half-scale mapping");

    // packed 24-bit: the second frame starts at byte 6, little endian, sign extended
    uint8_t b24[12] = {};
    pg::audio::writeRoutedFrame(b24, 1, 2, pg::audio::SampleFormat::Int24,
                                pg::audio::ChannelMode::StereoPair, 0, 1.0f, -0.5f);
    const int32_t r24 = static_cast<int32_t>(static_cast<uint32_t>(b24[9] | (b24[10] << 8) | (b24[11] << 16)) << 8) >> 8;
    check(b24[5] == 0 && b24[6] == 0xFF && b24[7] == 0xFF && b24[8] == 0x7F && std::abs(r24 + 4194304) <= 1,
          "Int24 packed mapping");
}

void testSettingsPersistence() {
    const auto tmpPath = std::filesystem::temp_directory_path() / L"pg_test_audio_settings.ini";
    std::error_code ec;
    std::filesystem::remove(tmpPath, ec);

    pg::audio::AudioSettings in{};
    in.driverMode = pg::audio::DriverMode::WasapiExclusive;
    in.deviceId = L"{0.0.0.00000000}.{12345678-1234-1234-1234-123456789abc}";
    in.deviceName = L"CABLE Input (VB-Audio Virtual Cable)";
    in.channelMode = pg::audio::ChannelMode::Mono;
    in.channelStart = 1;
    in.bufferSizeSamples = 512;
    in.midiDeviceName = L"USB MIDI Controller";

    check(pg::audio::saveAudioSettings(in, tmpPath), "saveAudioSettings should succeed");
    const auto out = pg::audio::loadAudioSettings(tmpPath);
    check(out.driverMode == in.driverMode, "driverMode round-trip");
    check(out.deviceId == in.deviceId, "deviceId round-trip");
    check(out.deviceName == in.deviceName, "deviceName round-trip");
    check(out.channelMode == in.channelMode, "channelMode round-trip");
    check(out.channelStart == in.channelStart, "channelStart round-trip");
    check(out.bufferSizeSamples == in.bufferSizeSamples, "bufferSizeSamples round-trip");
    check(out.midiDeviceName == in.midiDeviceName, "midiDeviceName round-trip");

    std::filesystem::remove(tmpPath, ec);
}

void testTestChime() {
    pg::audio::TestChime chime;
    check(!chime.active(), "TestChime starts inactive");
    chime.trigger(48000.0);
    check(chime.active(), "TestChime becomes active after trigger");
    float maxAmp = 0.0f;
    int count = 0;
    while (chime.active() && count < 48000) {
        float l = 0.0f, r = 0.0f;
        chime.nextSample(l, r);
        maxAmp = std::max(maxAmp, std::max(std::abs(l), std::abs(r)));
        ++count;
    }
    check(!chime.active(), "TestChime finishes cleanly within 1s");
    check(maxAmp > 0.1f && maxAmp <= 0.5f, "TestChime peak amplitude in expected range");
}

void testLiveWasapiEnumeration() {
    const auto devs = pg::audio::enumerateAudioOutputDevices();
    check(!devs.empty(), "enumerateAudioOutputDevices must return at least the Default entry");
    check(devs[0].id.empty() && devs[0].isDefault, "First entry must be Default output");
    std::cout << "Discovered " << devs.size() << " audio output option(s):\n";
    for (size_t i = 0; i < devs.size(); ++i) {
        std::cout << "  [" << i << "] " << pg::audio::toUtf8(devs[i].name)
                  << " (" << devs[i].mixChannels << " ch @ " << devs[i].mixSampleRate << " Hz)\n";
    }
}

} // namespace

int main() {
    testChannelOptions();
    testFrameRouting();
    testSettingsPersistence();
    testTestChime();
    testLiveWasapiEnumeration();

    if (gFailures == 0) {
        std::cout << "All audio output tests PASSED.\n";
        return 0;
    }
    std::cerr << gFailures << " audio output test(s) FAILED.\n";
    return 1;
}
