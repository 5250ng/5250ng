# Built-in AI assistant

Open **Settings → AI → Provider** to select a provider and model and
configure authentication. Open **View → Agent Panel** to use the assistant
in the current tab. **Settings → AI → Agent Panel** controls whether it
opens with new terminal tabs.

The assistant supports OpenAI and Anthropic with API key or OAuth 2.0
authentication. It can act on the terminal and generate
[5250script](5250script.md) from natural language descriptions. Use
**Settings → AI → Instructions** to edit the system prompt. Agent tools
require a model that supports tool calls. Configure them under **Settings →
AI → Tools**.

## Local models

For a self-hosted server such as [Ollama](https://docs.ollama.com/api/openai-compatibility)
or [LM Studio](https://lmstudio.ai/docs/developer/openai-compat), select
**Local AI** as the provider. Enter the server URL and model name, add an
API key if the server requires one, then test the connection and save.
Chat and script generation use the same endpoint.

| API format | Endpoint |
| --- | --- |
| OpenAI Chat Completions | `/v1/chat/completions` |
| OpenAI Responses | `/v1/responses` |
| Anthropic Messages | `/v1/messages` |
| Ollama native | `/api/chat` |

Auto-detect recognizes the endpoint paths and treats `/api` as Ollama. For
a root URL or `/v1`, it probes the routes and prefers Chat Completions,
Ollama, Messages, then Responses. Choose a format explicitly if detection
fails. Chat Completions and Messages support streamed replies. Responses
and Ollama display replies when they complete.

To connect an external agent to terminal sessions, see the [MCP guide](mcp.md).
