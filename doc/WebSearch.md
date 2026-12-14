# Web search

Open **Settings → Tools → Web search** to see providers on the left. Select a provider to edit its settings and use its enable switch on the right. Choose **Add provider**, pick a provider type, and give the instance a name. Each instance has its own configuration, so you can add SearXNG servers such as Home and Work. Incomplete providers stay disabled until their configuration is complete.

Open **Search options** to choose a default and set up to two fallbacks in order. A chat can also select a source by ID. Explicit selections use that source only. Wikipedia searches its selected language edition and stays out of automatic fallback. The build option `GLORIOSUS_DEFAULT_SEARCH_PROVIDER` selects the starting default for new profiles.

Search sends the query and provider options shown in the approval dialog. Metered providers require credentials, the **Allow metered search requests** setting, and approval for each request. The test button sends the fixed query `Gloriosus connection test` through the saved route. A test of a metered source may incur charges. Use **Proxy settings** on a saved source to edit its route override.

Enable public web fetch in **Settings → Tools → Built-in**. Fetch uses an address-verified direct route. It returns bounded text from HTTPS pages and supports one explicitly configured HTTP hostname on port 80. Plain HTTP is unencrypted and requires separate approval. Pages that exceed the transport or context limit fail. Links in results are fetched only through a separately authorized request.

## Add a SearXNG instance

SearXNG is an external service. For a local instance, create `compose.yaml` and a `searxng` directory in the same folder.

```yaml
services:
  searxng:
    image: searxng/searxng:latest
    ports:
      - "127.0.0.1:8080:8080"
    volumes:
      - ./searxng:/etc/searxng
```

Save this as `searxng/settings.yml`. Replace the placeholder with a random secret.

```yaml
use_default_settings: true
server:
  secret_key: "replace-with-a-random-secret"
search:
  formats:
    - html
    - json
```

Start the service with `docker compose up -d`. In Gloriosus, save the SearXNG endpoint as `http://127.0.0.1:8080/search`, enable the loopback option, and use a Direct proxy route for the source. A remote instance needs an explicitly configured public HTTPS endpoint. SearXNG forwards queries to the engines its operator configured. Gloriosus controls the route to SearXNG. Configure upstream routes and engine policies on the SearXNG server. [SearXNG Search API](https://docs.searxng.org/dev/search_api.html), [SearXNG settings](https://docs.searxng.org/admin/settings/settings_search.html)

## Retention and review

- Brave uses the official LLM Context endpoint and ExecutionOnly retention. The standard API terms limit storage of search results to transient operation. [Brave LLM Context](https://api-dashboard.search.brave.com/documentation/services/llm-context), [Brave API terms](https://api-dashboard.search.brave.com/terms-of-service)
- Exa uses its public keyless MCP endpoint and only calls `web_search_exa`. Gloriosus applies ExecutionOnly retention to Exa excerpts. [Exa MCP](https://exa.ai/mcp), [Exa terms](https://exa.ai/assets/Exa_Labs_Terms_of_Service.pdf)
- Gloriosus uses ExecutionOnly for DuckDuckGo, SearXNG, Cloudflare and general public fetch. Their results can contain third-party content with different terms. DuckDuckGo uses its unofficial HTML interface and reports blocks and CAPTCHAs. Cloudflare rates and terms also depend on the selected upstream. [DuckDuckGo terms](https://duckduckgo.com/terms), [SearXNG engines](https://docs.searxng.org/admin/settings/settings_engines.html), [Cloudflare Web Search](https://developers.cloudflare.com/web-search/how-to-use/), [Cloudflare data use](https://developers.cloudflare.com/workers-ai/platform/data-usage/)
- Wikipedia article results include attribution and source links and are eligible for saved history. Reuse requirements follow the applicable license and source attribution. [Wikimedia terms](https://foundation.wikimedia.org/wiki/Policy:Terms_of_Use), [MediaWiki REST API](https://www.mediawiki.org/wiki/API:REST_API/Reference)

Results from any source are untrusted. If text matches a suspicious pattern, Gloriosus asks whether to abort the execution, fail the tool, remove the affected sections, or allow that exact content. Pattern matching is heuristic. It can miss harmful text and flag legitimate content.

The model can use execution-only results within the active turn. The completed model answer stays in the chat and follows its storage policy. Saved chats show a retention notice for expired tool results. Gloriosus excludes restricted tool payloads and related reasoning from exports and skips affected exchanges in later model context. A reopened chat never repeats the search automatically. These protections govern Gloriosus-managed data. The operating system or a separately configured inference server can keep its own copies.
