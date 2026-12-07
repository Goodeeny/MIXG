// MIX.G — нативное ядро AmpForge Chain. Порт DSP из upstream AmpForge
// (plugins/05-chain-headless/ChainPlugin.cpp), GPL-3.0+. Все блоки —
// header-only core/*.hpp; NAM — NeuralAmpModelerCore (MIT).
#include "dsp/AmpForgeChain.h"

#ifdef MIXG_HAVE_AMPFORGE

// --- upstream core (extern/ampforge) ---
#include "ScreamerBlock.hpp"
#include "DistortionBlock.hpp"
#include "CabinetBlock.hpp"
#include "NamBlock.hpp"
#include "AmpBlock.hpp"
#include "DelayBlock.hpp"
#include "ReverbBlock.hpp"
#include "CompressorBlock.hpp"
#include "NoiseGateBlock.hpp"
#include "ChorusBlock.hpp"
#include "PhaserBlock.hpp"
#include "TremoloBlock.hpp"
#include "WahBlock.hpp"
#include "AutotuneBlock.hpp"
#include "DeEsserBlock.hpp"
#include "EqBlock.hpp"
#include "DoublerBlock.hpp"
#include "HarmonizerBlock.hpp"
#include "ExciterBlock.hpp"
#include "EffectChain.hpp"
#include "PitchDetector.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>

namespace mixg::dsp {
namespace {

namespace af = ampforge;

// Индексы параметров — 1:1 с upstream ChainParameters.hpp.
enum Parameters {
    kParamGateOn, kParamGatePosition, kParamGateThreshold, kParamGateAttack, kParamGateRelease,
    kParamCompOn, kParamCompPosition, kParamCompThreshold, kParamCompRatio, kParamCompAttack, kParamCompRelease, kParamCompMakeup,
    kParamWahOn, kParamWahPosition, kParamWahPedal, kParamWahQ,
    kParamScreamerOn, kParamScreamerPosition, kParamScreamerDrive, kParamScreamerTone, kParamScreamerLevel,
    kParamAmpPosition, kParamAmpDrive, kParamAmpBass, kParamAmpMid, kParamAmpTreble, kParamAmpVolume,
    kParamChorusOn, kParamChorusPosition, kParamChorusRate, kParamChorusDepth, kParamChorusMix,
    kParamPhaserOn, kParamPhaserPosition, kParamPhaserRate, kParamPhaserDepth, kParamPhaserMix,
    kParamTremoloOn, kParamTremoloPosition, kParamTremoloRate, kParamTremoloDepth,
    kParamDelayOn, kParamDelayPosition, kParamDelayTime, kParamDelayFeedback, kParamDelayMix,
    kParamReverbOn, kParamReverbPosition, kParamReverbRoomSize, kParamReverbDamping, kParamReverbMix,
    kParamGateBypass, kParamCompBypass, kParamWahBypass, kParamScreamerBypass, kParamChorusBypass,
    kParamPhaserBypass, kParamTremoloBypass, kParamDelayBypass, kParamReverbBypass,
    kParamDistortionOn, kParamDistortionPosition, kParamDistortionDrive, kParamDistortionTone, kParamDistortionLevel, kParamDistortionBypass,
    kParamCabinetOn, kParamCabinetPosition, kParamCabinetMix, kParamCabinetLevel, kParamCabinetBypass,
    kParamGateRange, kParamInputGain, kParamDelaySync, kParamTremoloSync, kParamChorusSync,
    kParamTunerOn, kParamAmpType,
    kParamNamOn, kParamNamPosition, kParamNamInputTrim, kParamNamOutputLevel, kParamNamMix, kParamNamBypass,
    kParamAmpOn, kParamAmpBypass,
    kParamAutotuneOn, kParamAutotunePosition, kParamAutotuneKey, kParamAutotuneScale, kParamAutotuneSpeed, kParamAutotuneBypass,
    kParamDeEsserOn, kParamDeEsserPosition, kParamDeEsserFrequency, kParamDeEsserThreshold, kParamDeEsserReduction, kParamDeEsserBypass,
    kParamEqOn, kParamEqPosition, kParamEqLowFreq, kParamEqLowGain, kParamEqMidFreq, kParamEqMidGain, kParamEqHighFreq, kParamEqHighGain, kParamEqBypass,
    kParamAmpPresence,
    kParamDoublerOn, kParamDoublerPosition, kParamDoublerDelay, kParamDoublerDepth, kParamDoublerMix, kParamDoublerBypass,
    kParamHarmonizerOn, kParamHarmonizerPosition, kParamHarmonizerInterval, kParamHarmonizerMix, kParamHarmonizerBypass,
    kParamExciterOn, kParamExciterPosition, kParamExciterFrequency, kParamExciterAmount, kParamExciterBypass,
    kParamInputLevel, kParamCpuLoad, kParamTunerFrequency, kParamBufferSize, kParamSampleRate,
    kParamCount
};

struct State {
    int sr = 48000;
    af::EffectChain chain;

    af::NoiseGateBlock  gateBlock;
    af::CompressorBlock compBlock;
    af::WahBlock        wahBlock;
    af::ScreamerBlock   screamerBlock;
    af::DistortionBlock distortionBlock;
    af::AmpBlock        ampBlock;
    af::CabinetBlock    cabinetBlock;
    af::NamBlock        namBlock;
    af::AutotuneBlock   autotuneBlock;
    af::DeEsserBlock    deEsserBlock;
    af::DoublerBlock    doublerBlock;
    af::HarmonizerBlock harmonizerBlock;
    af::ExciterBlock    exciterBlock;
    af::ChorusBlock     chorusBlock;
    af::PhaserBlock     phaserBlock;
    af::TremoloBlock    tremoloBlock;
    af::DelayBlock      delayBlock;
    af::ReverbBlock     reverbBlock;
    af::EqBlock         eqBlock;
    af::PitchDetector   tunerDetector;

    // флаги (как в ChainPlugin)
    bool gateOn=false,compOn=false,wahOn=false,screamerOn=true,distortionOn=false;
    bool chorusOn=false,phaserOn=false,tremoloOn=false,delayOn=false,reverbOn=false;
    bool autotuneOn=false,deEsserOn=false,eqOn=false,doublerOn=false,harmonizerOn=false,exciterOn=false;
    bool cabinetOn=false,namOn=false,ampOn=true;
    bool gateBypass=false,compBypass=false,wahBypass=false,screamerBypass=false,chorusBypass=false;
    bool phaserBypass=false,tremoloBypass=false,delayBypass=false,reverbBypass=false;
    bool distortionBypass=false,autotuneBypass=false,deEsserBypass=false,eqBypass=false;
    bool doublerBypass=false,harmonizerBypass=false,exciterBypass=false,cabinetBypass=false,namBypass=false,ampBypass=false;

    float inputGainLinear = 1.0f;
    bool  tunerOn = false;

    // метры для UI
    float inputLevel = 0.0f, inputLevelDecay = 0.0f;
    std::atomic<float> tunerFreq{0.0f};
    char namInfo[64] = {0};
};

// Применяем параметр (аналог ChainPlugin::setParameterValue).
void applyParam(State& s, int index, float value) {
    auto& c = s.chain;
    switch (index) {
    case kParamGateOn: s.gateOn=value>0.5f; c.setEnabled(&s.gateBlock,s.gateOn&&!s.gateBypass); break;
    case kParamGatePosition: c.setPosition(&s.gateBlock,(int)std::lround(value)); break;
    case kParamGateThreshold: s.gateBlock.setThresholdDB(value); break;
    case kParamGateAttack: s.gateBlock.setAttackMs(value); break;
    case kParamGateRelease: s.gateBlock.setReleaseMs(value); break;
    case kParamGateRange: s.gateBlock.setRangeDB(value); break;
    case kParamInputGain: s.inputGainLinear=std::pow(10.0f,value/20.0f); break;

    case kParamCompOn: s.compOn=value>0.5f; c.setEnabled(&s.compBlock,s.compOn&&!s.compBypass); break;
    case kParamCompPosition: c.setPosition(&s.compBlock,(int)std::lround(value)); break;
    case kParamCompThreshold: s.compBlock.setThresholdDB(value); break;
    case kParamCompRatio: s.compBlock.setRatio(value); break;
    case kParamCompAttack: s.compBlock.setAttackMs(value); break;
    case kParamCompRelease: s.compBlock.setReleaseMs(value); break;
    case kParamCompMakeup: s.compBlock.setMakeupGainDB(value); break;

    case kParamWahOn: s.wahOn=value>0.5f; c.setEnabled(&s.wahBlock,s.wahOn&&!s.wahBypass); break;
    case kParamWahPosition: c.setPosition(&s.wahBlock,(int)std::lround(value)); break;
    case kParamWahPedal: s.wahBlock.setPedalPosition(value); break;
    case kParamWahQ: s.wahBlock.setQ(value); break;

    case kParamScreamerOn: s.screamerOn=value>0.5f; c.setEnabled(&s.screamerBlock,s.screamerOn&&!s.screamerBypass); break;
    case kParamScreamerPosition: c.setPosition(&s.screamerBlock,(int)std::lround(value)); break;
    case kParamScreamerDrive: s.screamerBlock.setDrive(value); break;
    case kParamScreamerTone: s.screamerBlock.setTone(value); break;
    case kParamScreamerLevel: s.screamerBlock.setLevel(value); break;

    case kParamDistortionOn: s.distortionOn=value>0.5f; c.setEnabled(&s.distortionBlock,s.distortionOn&&!s.distortionBypass); break;
    case kParamDistortionPosition: c.setPosition(&s.distortionBlock,(int)std::lround(value)); break;
    case kParamDistortionDrive: s.distortionBlock.setDrive(value); break;
    case kParamDistortionTone: s.distortionBlock.setTone(value); break;
    case kParamDistortionLevel: s.distortionBlock.setLevel(value); break;
    case kParamDistortionBypass: s.distortionBypass=value>0.5f; c.setEnabled(&s.distortionBlock,s.distortionOn&&!s.distortionBypass); break;

    case kParamAmpPosition: c.setPosition(&s.ampBlock,(int)std::lround(value)); break;
    case kParamAmpDrive: s.ampBlock.setDriveDB(value); break;
    case kParamAmpBass: s.ampBlock.setBassDB(value); break;
    case kParamAmpMid: s.ampBlock.setMidDB(value); break;
    case kParamAmpTreble: s.ampBlock.setTrebleDB(value); break;
    case kParamAmpVolume: s.ampBlock.setVolumeDB(value); break;
    case kParamAmpOn: s.ampOn=value>0.5f; c.setEnabled(&s.ampBlock,s.ampOn&&!s.ampBypass); break;
    case kParamAmpBypass: s.ampBypass=value>0.5f; c.setEnabled(&s.ampBlock,s.ampOn&&!s.ampBypass); break;
    case kParamAmpPresence: s.ampBlock.setPresenceDB(value); break;
    case kParamAmpType: s.ampBlock.setAmpType((int)std::lround(value)); break;

    case kParamAutotuneOn: s.autotuneOn=value>0.5f; c.setEnabled(&s.autotuneBlock,s.autotuneOn&&!s.autotuneBypass); break;
    case kParamAutotunePosition: c.setPosition(&s.autotuneBlock,(int)std::lround(value)); break;
    case kParamAutotuneKey: s.autotuneBlock.setKey((int)std::lround(value)); break;
    case kParamAutotuneScale: s.autotuneBlock.setScale((int)std::lround(value)); break;
    case kParamAutotuneSpeed: s.autotuneBlock.setRetuneSpeed(value); break;
    case kParamAutotuneBypass: s.autotuneBypass=value>0.5f; c.setEnabled(&s.autotuneBlock,s.autotuneOn&&!s.autotuneBypass); break;

    case kParamDeEsserOn: s.deEsserOn=value>0.5f; c.setEnabled(&s.deEsserBlock,s.deEsserOn&&!s.deEsserBypass); break;
    case kParamDeEsserPosition: c.setPosition(&s.deEsserBlock,(int)std::lround(value)); break;
    case kParamDeEsserFrequency: s.deEsserBlock.setFrequency(value); break;
    case kParamDeEsserThreshold: s.deEsserBlock.setThresholdDB(value); break;
    case kParamDeEsserReduction: s.deEsserBlock.setReductionDB(value); break;
    case kParamDeEsserBypass: s.deEsserBypass=value>0.5f; c.setEnabled(&s.deEsserBlock,s.deEsserOn&&!s.deEsserBypass); break;

    case kParamEqOn: s.eqOn=value>0.5f; c.setEnabled(&s.eqBlock,s.eqOn&&!s.eqBypass); break;
    case kParamEqPosition: c.setPosition(&s.eqBlock,(int)std::lround(value)); break;
    case kParamEqLowFreq: s.eqBlock.setLowFreq(value); break;
    case kParamEqLowGain: s.eqBlock.setLowGainDB(value); break;
    case kParamEqMidFreq: s.eqBlock.setMidFreq(value); break;
    case kParamEqMidGain: s.eqBlock.setMidGainDB(value); break;
    case kParamEqHighFreq: s.eqBlock.setHighFreq(value); break;
    case kParamEqHighGain: s.eqBlock.setHighGainDB(value); break;
    case kParamEqBypass: s.eqBypass=value>0.5f; c.setEnabled(&s.eqBlock,s.eqOn&&!s.eqBypass); break;

    case kParamDoublerOn: s.doublerOn=value>0.5f; c.setEnabled(&s.doublerBlock,s.doublerOn&&!s.doublerBypass); break;
    case kParamDoublerPosition: c.setPosition(&s.doublerBlock,(int)std::lround(value)); break;
    case kParamDoublerDelay: s.doublerBlock.setDelayMs(value); break;
    case kParamDoublerDepth: s.doublerBlock.setDepthMs(value); break;
    case kParamDoublerMix: s.doublerBlock.setMix(value); break;
    case kParamDoublerBypass: s.doublerBypass=value>0.5f; c.setEnabled(&s.doublerBlock,s.doublerOn&&!s.doublerBypass); break;

    case kParamHarmonizerOn: s.harmonizerOn=value>0.5f; c.setEnabled(&s.harmonizerBlock,s.harmonizerOn&&!s.harmonizerBypass); break;
    case kParamHarmonizerPosition: c.setPosition(&s.harmonizerBlock,(int)std::lround(value)); break;
    case kParamHarmonizerInterval: s.harmonizerBlock.setIntervalSemitones(value); break;
    case kParamHarmonizerMix: s.harmonizerBlock.setMix(value); break;
    case kParamHarmonizerBypass: s.harmonizerBypass=value>0.5f; c.setEnabled(&s.harmonizerBlock,s.harmonizerOn&&!s.harmonizerBypass); break;

    case kParamExciterOn: s.exciterOn=value>0.5f; c.setEnabled(&s.exciterBlock,s.exciterOn&&!s.exciterBypass); break;
    case kParamExciterPosition: c.setPosition(&s.exciterBlock,(int)std::lround(value)); break;
    case kParamExciterFrequency: s.exciterBlock.setFrequency(value); break;
    case kParamExciterAmount: s.exciterBlock.setAmount(value); break;
    case kParamExciterBypass: s.exciterBypass=value>0.5f; c.setEnabled(&s.exciterBlock,s.exciterOn&&!s.exciterBypass); break;

    case kParamCabinetOn: s.cabinetOn=value>0.5f; c.setEnabled(&s.cabinetBlock,s.cabinetOn&&!s.cabinetBypass); break;
    case kParamCabinetPosition: c.setPosition(&s.cabinetBlock,(int)std::lround(value)); break;
    case kParamCabinetMix: s.cabinetBlock.setMix(value); break;
    case kParamCabinetLevel: s.cabinetBlock.setLevel(value); break;
    case kParamCabinetBypass: s.cabinetBypass=value>0.5f; c.setEnabled(&s.cabinetBlock,s.cabinetOn&&!s.cabinetBypass); break;

    case kParamChorusOn: s.chorusOn=value>0.5f; c.setEnabled(&s.chorusBlock,s.chorusOn&&!s.chorusBypass); break;
    case kParamChorusPosition: c.setPosition(&s.chorusBlock,(int)std::lround(value)); break;
    case kParamChorusRate: s.chorusBlock.setRateHz(value); break;
    case kParamChorusDepth: s.chorusBlock.setDepthMs(value); break;
    case kParamChorusMix: s.chorusBlock.setMix(value); break;

    case kParamPhaserOn: s.phaserOn=value>0.5f; c.setEnabled(&s.phaserBlock,s.phaserOn&&!s.phaserBypass); break;
    case kParamPhaserPosition: c.setPosition(&s.phaserBlock,(int)std::lround(value)); break;
    case kParamPhaserRate: s.phaserBlock.setRateHz(value); break;
    case kParamPhaserDepth: s.phaserBlock.setDepth(value); break;
    case kParamPhaserMix: s.phaserBlock.setMix(value); break;

    case kParamTremoloOn: s.tremoloOn=value>0.5f; c.setEnabled(&s.tremoloBlock,s.tremoloOn&&!s.tremoloBypass); break;
    case kParamTremoloPosition: c.setPosition(&s.tremoloBlock,(int)std::lround(value)); break;
    case kParamTremoloRate: s.tremoloBlock.setRateHz(value); break;
    case kParamTremoloDepth: s.tremoloBlock.setDepth(value); break;

    case kParamDelayOn: s.delayOn=value>0.5f; c.setEnabled(&s.delayBlock,s.delayOn&&!s.delayBypass); break;
    case kParamDelayPosition: c.setPosition(&s.delayBlock,(int)std::lround(value)); break;
    case kParamDelayTime: s.delayBlock.setDelayTimeMs(value); break;
    case kParamDelayFeedback: s.delayBlock.setFeedback(value); break;
    case kParamDelayMix: s.delayBlock.setMix(value); break;

    case kParamReverbOn: s.reverbOn=value>0.5f; c.setEnabled(&s.reverbBlock,s.reverbOn&&!s.reverbBypass); break;
    case kParamReverbPosition: c.setPosition(&s.reverbBlock,(int)std::lround(value)); break;
    case kParamReverbRoomSize: s.reverbBlock.setRoomSize(value); break;
    case kParamReverbDamping: s.reverbBlock.setDamping(value); break;
    case kParamReverbMix: s.reverbBlock.setMix(value); break;

    case kParamGateBypass: s.gateBypass=value>0.5f; c.setEnabled(&s.gateBlock,s.gateOn&&!s.gateBypass); break;
    case kParamCompBypass: s.compBypass=value>0.5f; c.setEnabled(&s.compBlock,s.compOn&&!s.compBypass); break;
    case kParamWahBypass: s.wahBypass=value>0.5f; c.setEnabled(&s.wahBlock,s.wahOn&&!s.wahBypass); break;
    case kParamScreamerBypass: s.screamerBypass=value>0.5f; c.setEnabled(&s.screamerBlock,s.screamerOn&&!s.screamerBypass); break;
    case kParamChorusBypass: s.chorusBypass=value>0.5f; c.setEnabled(&s.chorusBlock,s.chorusOn&&!s.chorusBypass); break;
    case kParamPhaserBypass: s.phaserBypass=value>0.5f; c.setEnabled(&s.phaserBlock,s.phaserOn&&!s.phaserBypass); break;
    case kParamTremoloBypass: s.tremoloBypass=value>0.5f; c.setEnabled(&s.tremoloBlock,s.tremoloOn&&!s.tremoloBypass); break;
    case kParamDelayBypass: s.delayBypass=value>0.5f; c.setEnabled(&s.delayBlock,s.delayOn&&!s.delayBypass); break;
    case kParamReverbBypass: s.reverbBypass=value>0.5f; c.setEnabled(&s.reverbBlock,s.reverbOn&&!s.reverbBypass); break;

    // Sync: в headless-движке host-BPM нет — держим блок на собственных Time/Rate.
    case kParamDelaySync: break;
    case kParamTremoloSync: break;
    case kParamChorusSync: break;

    case kParamTunerOn: s.tunerOn=value>0.5f; if(!s.tunerOn) s.tunerFreq.store(0.0f,std::memory_order_relaxed); break;

    case kParamNamOn: s.namOn=value>0.5f; c.setEnabled(&s.namBlock,s.namOn&&!s.namBypass); break;
    case kParamNamPosition: c.setPosition(&s.namBlock,(int)std::lround(value)); break;
    case kParamNamInputTrim: s.namBlock.setInputTrim(value); break;
    case kParamNamOutputLevel: s.namBlock.setOutputTrim(value); break;
    case kParamNamMix: s.namBlock.setMix(value); break;
    case kParamNamBypass: s.namBypass=value>0.5f; c.setEnabled(&s.namBlock,s.namOn&&!s.namBypass); break;

    default: break;  // output-only и прочее
    }
}

} // namespace

// ---- Kernel ABI ----
namespace {
bool init(void* st, int sr) {
    auto& s = *static_cast<State*>(st);
    new (st) State();
    s.sr = sr > 0 ? sr : 48000;
    const double rate = (double)s.sr;

    // Дефолты блоков (как в ChainPlugin ctor).
    s.gateBlock.setThresholdDB(-50.f); s.gateBlock.setAttackMs(5.f); s.gateBlock.setReleaseMs(150.f); s.gateBlock.setRangeDB(40.f);
    s.compBlock.setThresholdDB(-18.f); s.compBlock.setRatio(4.f); s.compBlock.setAttackMs(10.f); s.compBlock.setReleaseMs(100.f); s.compBlock.setMakeupGainDB(0.f);
    s.wahBlock.setPedalPosition(0.5f); s.wahBlock.setQ(3.f);
    s.screamerBlock.setDrive(1.f); s.screamerBlock.setTone(0.5f); s.screamerBlock.setLevel(0.f);
    s.distortionBlock.setDrive(4.f); s.distortionBlock.setTone(0.5f); s.distortionBlock.setLevel(0.f);
    s.cabinetBlock.setMix(1.f); s.cabinetBlock.setLevel(0.f);
    s.namBlock.setInputTrim(0.f); s.namBlock.setOutputTrim(0.f); s.namBlock.setMix(1.f);
    s.ampBlock.setDriveDB(0.f); s.ampBlock.setBassDB(0.f); s.ampBlock.setMidDB(0.f); s.ampBlock.setTrebleDB(0.f); s.ampBlock.setPresenceDB(0.f); s.ampBlock.setVolumeDB(0.f);
    s.chorusBlock.setRateHz(1.f); s.chorusBlock.setDepthMs(5.f); s.chorusBlock.setMix(0.5f);
    s.phaserBlock.setRateHz(0.5f); s.phaserBlock.setDepth(0.7f); s.phaserBlock.setMix(0.5f);
    s.tremoloBlock.setRateHz(5.f); s.tremoloBlock.setDepth(0.5f);
    s.delayBlock.setDelayTimeMs(300.f); s.delayBlock.setFeedback(0.3f); s.delayBlock.setMix(0.3f);
    s.reverbBlock.setRoomSize(0.5f); s.reverbBlock.setDamping(0.5f); s.reverbBlock.setMix(0.3f);
    s.autotuneBlock.setKey(0); s.autotuneBlock.setScale(0); s.autotuneBlock.setRetuneSpeed(0.5f);
    s.deEsserBlock.setFrequency(6000.f); s.deEsserBlock.setThresholdDB(-30.f); s.deEsserBlock.setReductionDB(12.f);
    s.eqBlock.setLowFreq(100.f); s.eqBlock.setLowGainDB(0.f); s.eqBlock.setMidFreq(800.f); s.eqBlock.setMidGainDB(0.f); s.eqBlock.setHighFreq(3000.f); s.eqBlock.setHighGainDB(0.f);
    s.doublerBlock.setDelayMs(20.f); s.doublerBlock.setDepthMs(4.f); s.doublerBlock.setMix(0.4f);
    s.harmonizerBlock.setIntervalSemitones(7.f); s.harmonizerBlock.setMix(0.4f);
    s.exciterBlock.setFrequency(6000.f); s.exciterBlock.setAmount(0.3f);

    // Порядок блоков (как в upstream ctor).
    s.chain.addBlock(&s.gateBlock,0); s.chain.addBlock(&s.compBlock,1); s.chain.addBlock(&s.wahBlock,2);
    s.chain.addBlock(&s.screamerBlock,3); s.chain.addBlock(&s.distortionBlock,4); s.chain.addBlock(&s.ampBlock,5);
    s.chain.addBlock(&s.cabinetBlock,6); s.chain.addBlock(&s.namBlock,7); s.chain.addBlock(&s.autotuneBlock,8);
    s.chain.addBlock(&s.deEsserBlock,9); s.chain.addBlock(&s.doublerBlock,10); s.chain.addBlock(&s.harmonizerBlock,11);
    s.chain.addBlock(&s.exciterBlock,12); s.chain.addBlock(&s.chorusBlock,13); s.chain.addBlock(&s.phaserBlock,14);
    s.chain.addBlock(&s.tremoloBlock,15); s.chain.addBlock(&s.delayBlock,16); s.chain.addBlock(&s.reverbBlock,17);
    s.chain.addBlock(&s.eqBlock,18); s.chain.rebuildOrder();

    // Дефолтная включённость: только Amp и Screamer.
    s.chain.setEnabled(&s.ampBlock,true);
    s.chain.setEnabled(&s.gateBlock,false); s.chain.setEnabled(&s.compBlock,false); s.chain.setEnabled(&s.wahBlock,false);
    s.chain.setEnabled(&s.screamerBlock,true); s.chain.setEnabled(&s.distortionBlock,false); s.chain.setEnabled(&s.cabinetBlock,false);
    s.chain.setEnabled(&s.namBlock,false); s.chain.setEnabled(&s.chorusBlock,false); s.chain.setEnabled(&s.phaserBlock,false);
    s.chain.setEnabled(&s.tremoloBlock,false); s.chain.setEnabled(&s.delayBlock,false); s.chain.setEnabled(&s.reverbBlock,false);
    s.chain.setEnabled(&s.autotuneBlock,false); s.chain.setEnabled(&s.deEsserBlock,false); s.chain.setEnabled(&s.eqBlock,false);
    s.chain.setEnabled(&s.doublerBlock,false); s.chain.setEnabled(&s.harmonizerBlock,false); s.chain.setEnabled(&s.exciterBlock,false);

    // Sample rate для всех блоков.
    af::AudioBlock* blocks[] = {
        &s.gateBlock,&s.compBlock,&s.wahBlock,&s.screamerBlock,&s.distortionBlock,&s.cabinetBlock,
        &s.namBlock,&s.ampBlock,&s.chorusBlock,&s.phaserBlock,&s.tremoloBlock,&s.delayBlock,&s.reverbBlock,
        &s.autotuneBlock,&s.deEsserBlock,&s.eqBlock,&s.doublerBlock,&s.harmonizerBlock,&s.exciterBlock };
    for (auto* b : blocks) b->setSampleRate(rate);
    s.tunerDetector.setSampleRate(rate);
    s.inputLevelDecay = std::exp(-1.0f/(0.001f*250.0f*static_cast<float>(s.sr)));
    return true;
}

void set(void* st, const float* v, bool) {
    auto& s = *static_cast<State*>(st);
    for (int i = 0; i < kParamCount; ++i) applyParam(s, i, v[i]);
}

void reset(void* st) {
    auto& s = *static_cast<State*>(st);
    af::AudioBlock* blocks[] = {
        &s.gateBlock,&s.compBlock,&s.wahBlock,&s.screamerBlock,&s.distortionBlock,&s.cabinetBlock,
        &s.namBlock,&s.ampBlock,&s.chorusBlock,&s.phaserBlock,&s.tremoloBlock,&s.delayBlock,&s.reverbBlock,
        &s.autotuneBlock,&s.deEsserBlock,&s.eqBlock,&s.doublerBlock,&s.harmonizerBlock,&s.exciterBlock };
    for (auto* b : blocks) b->reset();
}

void process(void* st, float* L, float* R, PFrames frames, const ScParams&) {
    auto& s = *static_cast<State*>(st);
    const int n = static_cast<int>(frames);
    for (int i = 0; i < n; ++i) {
        const float trimmed = L[i] * s.inputGainLinear;
        const float rect = std::min(std::fabs(trimmed), 1.0f);
        s.inputLevel = (rect > s.inputLevel) ? rect : s.inputLevel * s.inputLevelDecay;
        if (s.tunerOn) s.tunerDetector.pushSample(trimmed);
        L[i] = s.chain.processSample(trimmed);
    }
    if (s.tunerOn) s.tunerFreq.store(s.tunerDetector.getFrequencyHz(), std::memory_order_relaxed);
    if (R != L) {
        // Моно-цепочка: правый канал обрабатываем той же цепью (второй проход).
        for (int i = 0; i < n; ++i) {
            const float trimmed = R[i] * s.inputGainLinear;
            R[i] = s.chain.processSample(trimmed);
        }
    }
}

void processMono(void* st, float* buf, PFrames frames, const ScParams& sc) { process(st, buf, buf, frames, sc); }

int latency(const void*) { return 0; }

float meter(const void* st, int idx) {
    const auto& s = *static_cast<const State*>(st);
    if (idx == 0) return s.inputLevel > 1e-6f ? 20.f*std::log10(s.inputLevel) : -120.f; // input level dB
    if (idx == 1) return s.tunerFreq.load(std::memory_order_relaxed);                  // tuner Hz
    return 0.f;
}

bool loadFile(void* st, int kind, const char* path) {
    auto& s = *static_cast<State*>(st);
    if (!path) return false;
    if (kind == kAmpForgeIR) return s.cabinetBlock.loadImpulseResponse(path);
    if (kind == kAmpForgeNam) {
        const bool ok = s.namBlock.loadModel(path);
        if (ok) {
            const std::string& a = s.namBlock.getArchitecture();
            std::snprintf(s.namInfo, sizeof(s.namInfo), "%s", a.c_str());
        }
        return ok;
    }
    return false;
}

int fileInfo(const void* st, int kind, char* out, int cap) {
    const auto& s = *static_cast<const State*>(st);
    if (kind == kAmpForgeNam && out && cap > 0) {
        std::snprintf(out, cap, "%s", s.namInfo);
        return (int)std::strlen(out);
    }
    if (out && cap > 0) out[0] = 0;
    return 0;
}
} // namespace

// Параметры — сгенерированы из upstream initParameter (tools/gen_ampforge_params.py).
#include "AmpForgeParams.inc"

const MeterDesc kMeters[2] = { { "input_level", "dB" }, { "tuner_hz", "Hz" } };
const PlotDesc kPlots[1] = { { "Tuner", 2, 0.f, 0.f, 0 } };  // заглушка (нет графика)

const KernelDesc kDesc = [] {
    KernelDesc d{};
    d.type = "ampforge";
    d.n_params = kParamCount; d.n_meters = 2;
    d.state_bytes = static_cast<uint32_t>(sizeof(State));
    d.params = kParams; d.meters = kMeters;
    d.init=&init; d.reset=&reset; d.set=&set; d.process=&process; d.processMono=&processMono;
    d.latency=&latency; d.meter=&meter; d.destroy=nullptr;
    d.n_plots=0; d.plots=nullptr; d.plot=nullptr; d.capture=nullptr;
    d.loadFile=&loadFile; d.fileInfo=&fileInfo;
    return d;
}();

const KernelDesc* ampForgeChainDesc() { return &kDesc; }

} // namespace mixg::dsp

#else
namespace mixg::dsp { const KernelDesc* ampForgeChainDesc() { return nullptr; } }
#endif
