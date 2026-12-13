import os
from mmap_ninja.ragged import RaggedMmap
from microwakeword.audio.clips import Clips
from microwakeword.audio.augmentation import Augmentation
from microwakeword.audio.spectrograms import SpectrogramGeneration

# Beam-domain clips already carry room/beam spectrum; keep only
# light level/color augmentation so we don't train away the
# distribution we just synthesized.
aug = Augmentation(augmentation_duration_s=3.2, min_gain_db=-35, max_gain_db=20,
    augmentation_probabilities={"SevenBandParametricEQ":0.05,"TanhDistortion":0.02,"PitchShift":0.03,"BandStopFilter":0.02,"AddColorNoise":0.0,"AddBackgroundNoise":0.0,"Gain":1.0,"RIR":0.0},
    min_jitter_s=0.195, max_jitter_s=0.205)
aug_none = Augmentation(augmentation_duration_s=3.2, min_gain_db=-35, max_gain_db=20,
    augmentation_probabilities={k:0.0 for k in ["SevenBandParametricEQ","TanhDistortion","PitchShift","BandStopFilter","AddColorNoise","AddBackgroundNoise","Gain","RIR"]},
    min_jitter_s=0.195, max_jitter_s=0.205)

for label in ["positive", "negative"]:
    for split, out_split in [("train", "training"), ("val", "validation"),
                             ("test", "testing")]:
        clips = Clips(input_directory=f"data/beam6/{split}/{label}",
                      file_pattern="*.wav", remove_silence=False)
        slide = 10 if split == "train" else 1
        spec = SpectrogramGeneration(
            clips=clips,
            augmenter=(aug if split == "train" else aug_none),
            slide_frames=slide, step_ms=10)
        out = f"features_beam6_{label}/{out_split}"
        os.makedirs(out, exist_ok=True)
        RaggedMmap.from_generator(
            out_dir=os.path.join(out, "wakeword_mmap"),
            sample_generator=spec.spectrogram_generator(
                repeat=(2 if split == "train" else 1)),
            batch_size=100, verbose=True)
        print("done", label, split, flush=True)
