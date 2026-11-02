"""
Library Survey CLI - Command Line Entrypoint.
Provides commands for running Sitting 1 (inventory), Sitting 2 (measurement cards),
and Sitting 3 (ground truth aggregation).
"""
import argparse
import sys
from pathlib import Path

from tools.library_survey.aggregate import export_ground_truth
from tools.library_survey.inventory import run_inventory
from tools.library_survey.measure import measure_corpus


def parse_arguments() -> argparse.Namespace:
    """Parses command line arguments for library survey sittings.

    Why: Provides clean interface for Sowily or scripts to invoke sittings.
    """
    parser = argparse.ArgumentParser(description="Tocco DAW - Library Survey Toolchain")
    parser.add_argument("--dir", type=str, nargs="+", help="Candidate audio directory paths to scan.")
    parser.add_argument("--out", type=str, default="assets/theory", help="Output directory for ground truth assets.")
    parser.add_argument("--cards-dir", type=str, default="tools/library_survey/measurement_cards", help="Cards dir.")
    parser.add_argument("--min-sample", type=int, default=3, help="Minimum sample size threshold for active tags.")
    return parser.parse_args()


def main() -> int:
    """Main CLI driver running Sitting 1, 2, and 3 sequentially.

    Why: One-line toolchain invocation for corpus measurement & ground truth generation.
    """
    args = parse_arguments()
    if not args.dir:
        print("Usage: python -m tools.library_survey.cli --dir <path_to_audio_folder>")
        return 1

    candidate_paths = [Path(p) for p in args.dir]
    cards_dir = Path(args.cards_dir)
    output_dir = Path(args.out)

    print("=== Sitting 1: Running Corpus Inventory ===")
    inv_report = run_inventory(candidate_paths, output_dir / "inventory_report.json")
    print(f"Scanned {inv_report['total_files']} files across {len(candidate_paths)} directories.")
    print(f"Recommendation: {inv_report['assessment']['recommendation'].upper()} ({inv_report['assessment']['reason']})")

    if inv_report['assessment']['recommendation'] == "insufficient_corpus":
        print("Stopping survey early due to insufficient corpus.")
        return 0

    print("\n=== Sitting 2: Generating Measurement Cards ===")
    files_to_measure = [Path(f["path"]) for f in inv_report["files"]]
    cards = measure_corpus(files_to_measure, cards_dir)
    print(f"Generated/cached {len(cards)} measurement cards in {cards_dir}.")

    print("\n=== Sitting 3: Aggregating Ground Truth Assets ===")
    summary = export_ground_truth(cards_dir, output_dir, [str(p) for p in candidate_paths], args.min_sample)
    print(f"Exported {summary['genres_exported']} genres and {summary['moods_exported']} moods to {output_dir}.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
