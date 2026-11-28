# FactoryGuard Independent TestBuild Package

- Start: `pwsh -File .\start.ps1`
- URL: `http://127.0.0.1:9995`
- Stop: `pwsh -File .\stop.ps1`
- Accounts: `data/test-credentials.txt` (local secret; do not share or commit)
- Videos: `videos-for-test/`
- LLM metadata: `config/test-provider.json`

The root account configures the LLM provider from the System Settings page. The API key is only present in the save request and is stored by fg-data with Windows DPAPI protection.
