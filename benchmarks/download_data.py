"""Download the README benchmark corpora. Install datamule-hub and set DATAMULE_API_KEY."""
from pathlib import Path

from datamulehub import sec_filings_archive

ROOT = Path(__file__).resolve().parent
ANNUAL = ["10-K", "10-K/A"]
CURRENT = ["8-K", "8-K/A"]


def download(name, **filters):
    # Datamulehub writes TAR shards by default.
    sec_filings_archive.download_tar(
        output_dir=str(ROOT / name),
        **filters,
    )


if __name__ == "__main__":
    # Download primary forms; the HTML benchmarks select .htm/.html files.
    download("html_2025_10k", submission_type=ANNUAL, document_type=ANNUAL,
             filing_date=("2025-01-01", "2025-12-31"))
    download("html_2020_8k", submission_type=CURRENT, document_type=CURRENT,
             filing_date=("2020-01-01", "2020-12-31"))
    forms = ANNUAL + ["10-Q", "10-Q/A"] + CURRENT
    download("html_msft", cik=789019, submission_type=forms, document_type=forms,
             filing_date=("1993-01-01", "2026-12-05"))

    # Freeze the date cutoff and sample size; the README supplied no original file lists.
    download("pdf_100", submission_type=ANNUAL, document_type=ANNUAL, filename="%.pdf",
             filing_date=("2020-01-01", "2026-12-05"), page=1, page_size=100)
    # Older documents often have no original filename. Select their first document;
    # these same 1,000 files serve both the partial-SGML and plain-text benchmarks.
    download("pre2000", sequence=1, filing_date=("1993-01-01", "1999-12-31"),
             page=1, page_size=1000)
