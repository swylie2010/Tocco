"""
Library Survey - Sitting 3: Ground Truth Aggregation Module.
Aggregates measurement cards into genres.json and moods.json theory files
with full provenance, sample size enforcement, and similarity embedding index.
"""
import datetime
import json
from pathlib import Path
from typing import Any, Dict, List, Tuple
import numpy as np


def load_cards(cards_dir: Path) -> List[Dict[str, Any]]:
    """Loads all measurement card JSON files from cards directory.

    Why: Aggregates all measured song facts into statistical distributions.
    """
    cards = []
    if not cards_dir.exists() or not cards_dir.is_dir():
        return cards
    try:
        for p in cards_dir.glob("*.json"):
            with open(p, "r", encoding="utf-8") as f:
                cards.append(json.load(f))
    except Exception:
        pass
    return cards


def group_cards_by_tag(cards: List[Dict[str, Any]], tag_key: str = "genre") -> Dict[str, List[Dict[str, Any]]]:
    """Groups measurement cards by tag string (genre or mood).

    Why: Clusters tracks into categorical buckets for statistical derivation.
    """
    groups: Dict[str, List[Dict[str, Any]]] = {}
    for card in cards:
        tags = card.get("metadata_tags", {})
        val = tags.get(tag_key, "").strip()
        if val:
            norm_key = val.title()
            groups.setdefault(norm_key, []).append(card)
    return groups


def calculate_stats(values: List[float]) -> Dict[str, float]:
    """Calculates mean, std, median, min, and max for a list of floats.

    Why: Ground truth statistical distribution parameters.
    """
    if not values:
        return {"mean": 0.0, "std": 0.0, "median": 0.0, "min": 0.0, "max": 0.0}
    arr = np.array(values, dtype=float)
    return {
        "mean": round(float(np.mean(arr)), 2),
        "std": round(float(np.std(arr)), 2),
        "median": round(float(np.median(arr)), 2),
        "min": round(float(np.min(arr)), 2),
        "max": round(float(np.max(arr)), 2),
    }


def aggregate_group_metrics(cards: List[Dict[str, Any]]) -> Dict[str, Any]:
    """Computes measured tempo, key, mode, energy, and section stats for a tag group.

    Why: Derives genre/mood traits directly from Sowily's own record collection.
    """
    bpms = [c["measurements"]["tempo"]["bpm"] for c in cards if "measurements" in c]
    energies = [c["measurements"]["energy"]["mean_rms"] for c in cards if "measurements" in c]
    durations = [c.get("duration_sec", 0.0) for c in cards]
    
    key_counts: Dict[str, int] = {}
    mode_counts: Dict[str, int] = {}
    for c in cards:
        k = c.get("measurements", {}).get("key", {}).get("key_root", "C")
        m = c.get("measurements", {}).get("key", {}).get("mode", "major")
        key_counts[k] = key_counts.get(k, 0) + 1
        mode_counts[m] = mode_counts.get(m, 0) + 1

    total = float(len(cards))
    mode_dist = {m: round(cnt / total, 2) for m, cnt in mode_counts.items()}

    return {
        "sample_size": len(cards),
        "tempo": calculate_stats(bpms),
        "energy": calculate_stats(energies),
        "structure_length_sec": calculate_stats(durations),
        "key_distribution": key_counts,
        "mode_distribution": mode_dist,
    }


def aggregate_tag_profiles(
    cards: List[Dict[str, Any]], tag_key: str, min_sample_size: int = 3
) -> Tuple[Dict[str, Any], Dict[str, Any]]:
    """Aggregates profiles and separates active profiles from insufficient ones.

    Why: Excludes insufficient sample size tags to prevent lying stats.
    """
    groups = group_cards_by_tag(cards, tag_key)
    active = {}
    insufficient = {}
    
    for tag_name, card_list in groups.items():
        profile = aggregate_group_metrics(card_list)
        if len(card_list) >= min_sample_size:
            active[tag_name] = profile
        else:
            insufficient[tag_name] = {
                "sample_size": len(card_list),
                "status": "insufficient",
                "reason": f"Sample size {len(card_list)} < minimum required ({min_sample_size}).",
            }
            
    return active, insufficient


def generate_embedding_vector(card: Dict[str, Any]) -> List[float]:
    """Generates a 4D feature vector for song similarity search.

    Why: Enables local 'find me something like this' search queries.
    """
    meas = card.get("measurements", {})
    bpm = meas.get("tempo", {}).get("bpm", 120.0)
    energy = meas.get("energy", {}).get("mean_rms", 0.1)
    mode_val = 1.0 if meas.get("key", {}).get("mode", "major") == "major" else 0.0
    dur = card.get("duration_sec", 180.0)
    
    # Normalized feature vector: [bpm/200, energy/1.0, mode, dur/600]
    return [
        round(min(1.0, bpm / 200.0), 3),
        round(min(1.0, energy / 1.0), 3),
        mode_val,
        round(min(1.0, dur / 600.0), 3),
    ]


def build_embedding_index(cards: List[Dict[str, Any]]) -> Dict[str, Any]:
    """Builds content-hash indexed similarity embedding store.

    Why: Stage 4 local vector search index requirement.
    """
    index = {}
    for card in cards:
        chash = card.get("content_hash", "")
        if chash:
            index[chash] = {
                "file_name": card.get("file_name", ""),
                "tags": card.get("metadata_tags", {}),
                "vector": generate_embedding_vector(card),
            }
    return index


def export_ground_truth(
    cards_dir: Path, output_assets_dir: Path, drives: List[str] = None, min_sample_size: int = 3
) -> Dict[str, Any]:
    """Exports ground truth genres.json, moods.json, and embeddings.json files.

    Why: Main Sitting 3 entrypoint delivering data files into assets/theory/.
    """
    cards = load_cards(cards_dir)
    active_genres, insuff_genres = aggregate_tag_profiles(cards, "genre", min_sample_size)
    active_moods, insuff_moods = aggregate_tag_profiles(cards, "mood", min_sample_size)
    embeddings = build_embedding_index(cards)

    provenance = {
        "sample_size": len(cards),
        "scan_date": datetime.date.today().isoformat(),
        "confidence": "high" if len(cards) >= 10 else "low",
        "drives": drives or ["local"],
        "min_sample_size_threshold": min_sample_size,
    }

    genres_doc = {"provenance": provenance, "genres": active_genres, "insufficient_genres": insuff_genres}
    moods_doc = {"provenance": provenance, "moods": active_moods, "insufficient_moods": insuff_moods}
    embeddings_doc = {"provenance": provenance, "embeddings": embeddings}

    output_assets_dir.mkdir(parents=True, exist_ok=True)
    
    with open(output_assets_dir / "genres.json", "w", encoding="utf-8") as f:
        json.dump(genres_doc, f, indent=2)
    with open(output_assets_dir / "moods.json", "w", encoding="utf-8") as f:
        json.dump(moods_doc, f, indent=2)
    with open(output_assets_dir / "embeddings.json", "w", encoding="utf-8") as f:
        json.dump(embeddings_doc, f, indent=2)

    return {"genres_exported": len(active_genres), "moods_exported": len(active_moods), "total_cards": len(cards)}
