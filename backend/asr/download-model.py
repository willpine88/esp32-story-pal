"""One-time networked provisioning; serving subsequently stays offline."""

from huggingface_hub import snapshot_download

print(snapshot_download("CohereLabs/cohere-transcribe-2.0"))
