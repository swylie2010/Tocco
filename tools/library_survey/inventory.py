"""
Library Survey - Sitting 1: Corpus Inventory Module.
Performs read-only scanning of candidate audio folders to measure tag quality,
genre spelling diversity, and issue an honest go/no-go recommendation.
"""
import hashlib
import json
import os
import struct
import wave
from pathlib import Path
from typing import Any, Dict, List, Optional


AUDIO_EXTENSIONS = {".wav", ".aif", ".aiff", ".mp3", ".flac", ".m4a", ".ogg"}


def compute_file_hash(file_path: Path) -> str:
    """Computes SHA-256 hash of a file for immutability verification.

    Why: Guarantees read-only survey integrity per Rule 25 proof requirements.
    """
    hasher = hashlib.sha256()
    try:
        with open(file_path, "rb") as f:
            for chunk in iter(lambda: f.read(65536), b""):
                hasher.update(chunk)
        return hasher.hexdigest()
    except Exception as err:
        return f"error:{str(err)}"


def read_wave_metadata(file_path: Path) -> Dict[str, Any]:
    """Reads header info from WAV audio files defensively.

    Why: Provides exact sample rate, channel count, and duration.
    """
    try:
        with wave.open(str(file_path), "rb") as wf:
            frames = wf.getnframes()
            rate = wf.getframerate()
            duration = frames / float(rate) if rate > 0 else 0.0
            return {
                "sample_rate": rate,
                "channels": wf.getnchannels(),
                "duration_sec": round(duration, 2),
                "format": "wav",
            }
    except Exception:
        return {"duration_sec": 0.0, "format": file_path.suffix.lstrip(".")}


def parse_id3_frames(data: bytes) -> Dict[str, str]:
    """Parses basic ID3v2 tag strings from raw byte header.

    Why: Extracts artist, title, album, genre tags from MP3s without external dependencies.
    """
    tags = {}
    try:
        if len(data) < 10 or data[:3] != b"ID3":
            return tags
        idx = 10
        tag_map = {b"TPE1": "artist", b"TIT2": "title", b"TALB": "album", b"TCON": "genre", b"TDRC": "year"}
        while idx < len(data) - 10:
            frame_id = data[idx:idx+4]
            if frame_id not in tag_map or frame_id == b"\x00\x00\x00\x00":
                idx += 1
                continue
            frame_size = struct.unpack(">I", data[idx+4:idx+8])[0]
            if frame_size <= 0 or idx + 10 + frame_size > len(data):
                break
            raw_val = data[idx+10:idx+10+frame_size]
            val_str = raw_val.decode("latin-1", errors="ignore").strip("\x00\x01\x03 ")
            tags[tag_map[frame_id]] = val_str
            idx += 10 + frame_size
    except Exception:
        pass
    return tags


def read_file_metadata(file_path: Path) -> Dict[str, Any]:
    """Reads metadata tags and audio details from candidate audio file.

    Why: Single read entrypoint handling WAV, MP3, and fallback formats safely.
    """
    ext = file_path.suffix.lower()
    info = {"path": str(file_path), "file_name": file_path.name, "extension": ext, "size_bytes": 0}
    try:
        info["size_bytes"] = file_path.stat().st_size
    except Exception:
        pass
    
    tags = {"title": "", "artist": "", "album": "", "genre": "", "year": "", "mood": ""}
    if ext in {".wav", ".aif", ".aiff"}:
        info.update(read_wave_metadata(file_path))
    elif ext == ".mp3":
        try:
            with open(file_path, "rb") as f:
                header = f.read(4096)
                tags.update(parse_id3_frames(header))
        except Exception:
            pass

    info["tags"] = tags
    return info


def scan_candidate_directory(dir_path: Path) -> List[Dict[str, Any]]:
    """Scans a single candidate directory recursively for audio files.

    Why: Aggregates file records while leaving files completely untouched.
    """
    records = []
    if not dir_path.exists() or not dir_path.is_dir():
        return records
    try:
        for root, _, files in os.walk(dir_path):
            for file_name in files:
                p = Path(root) / file_name
                if p.suffix.lower() in AUDIO_EXTENSIONS:
                    records.append(read_file_metadata(p))
    except Exception:
        pass
    return records


def calculate_tag_quality(file_records: List[Dict[str, Any]]) -> Dict[str, Any]:
    """Calculates tag completion percentages and genre string diversity.

    Why: Identifies forty spellings of 'Alt Rock' and missing tag problems.
    """
    total = len(file_records)
    if total == 0:
        return {"has_genre_pct": 0.0, "has_artist_pct": 0.0, "has_album_pct": 0.0, "distinct_genres": {}}
    
    genres_count: Dict[str, int] = {}
    genre_hits = artist_hits = album_hits = year_hits = 0

    for rec in file_records:
        tags = rec.get("tags", {})
        g = tags.get("genre", "").strip()
        if g:
            genre_hits += 1
            genres_count[g] = genres_count.get(g, 0) + 1
        if tags.get("artist", "").strip():
            artist_hits += 1
        if tags.get("album", "").strip():
            album_hits += 1
        if tags.get("year", "").strip():
            year_hits += 1

    return {
        "has_genre_pct": round((genre_hits / total) * 100.0, 1),
        "has_artist_pct": round((artist_hits / total) * 100.0, 1),
        "has_album_pct": round((album_hits / total) * 100.0, 1),
        "has_year_pct": round((year_hits / total) * 100.0, 1),
        "distinct_genres_count": len(genres_count),
        "distinct_genres": genres_count,
    }


def evaluate_recommendation(total_files: int, tag_quality: Dict[str, Any]) -> Dict[str, Any]:
    """Generates an honest go/no-go recommendation based on corpus metrics.

    Why: Provides an honest assessment before proceeding to feature extraction.
    """
    genre_pct = tag_quality.get("has_genre_pct", 0.0)
    if total_files < 3:
        return {"recommendation": "insufficient_corpus", "reason": "Fewer than 3 audio files found."}
    if genre_pct < 30.0:
        return {"recommendation": "needs_tag_tidying", "reason": f"Only {genre_pct}% files carry genre tags."}
    return {"recommendation": "go", "reason": f"Corpus is sufficient ({total_files} files, {genre_pct}% tagged)."}


def run_inventory(candidate_dirs: List[Path], output_json: Optional[Path] = None) -> Dict[str, Any]:
    """Orchestrates Sitting 1 inventory pass over candidate directory paths.

    Why: Entrypoint producing structured JSON inventory summary report.
    """
    all_records = []
    dir_summaries = {}
    for d in candidate_dirs:
        recs = scan_candidate_directory(d)
        dir_summaries[str(d)] = len(recs)
        all_records.extend(recs)

    quality = calculate_tag_quality(all_records)
    rec = evaluate_recommendation(len(all_records), quality)
    
    report = {
        "total_files": len(all_records),
        "directories_scanned": dir_summaries,
        "tag_quality": quality,
        "assessment": rec,
        "files": all_records,
    }

    if output_json:
        try:
            output_json.parent.mkdir(parents=True, exist_ok=True)
            with open(output_json, "w", encoding="utf-8") as f:
                json.dump(report, f, indent=2)
        except Exception:
            pass

    return report
