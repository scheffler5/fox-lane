# Security

foxlane opens untrusted web pages with a real browser and hands their text to an AI agent. Treat it accordingly.

- Run it in a container or virtual machine without access to anything you would not give a web page.
- Page text is wrapped in untrusted markers. That lowers the risk of prompt injection; it does not remove it.
- Private and loopback addresses are blocked unless `--allow-private` / `--allow-host` say otherwise.
- Typing passwords, paying and deleting are blocked unless `--allow-sensitive` is given.
- There is no HTTP transport and no authentication: the daemon speaks over stdio to the process that started it.

The model behind these rules is in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md#security-model).

To report a vulnerability, open a private security advisory on the repository instead of a public issue.
