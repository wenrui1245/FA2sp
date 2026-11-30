# External resource provider

FA2sp can optionally query a standalone resource service through a versioned byte protocol. The public adapter contains process management, framing and native decoded MIX directory access only. There is no archive decryption implementation or embedded reader profile in this repository. The separate program is built/distributed independently and is not linked into FA2sp.

Place Kaleidoscope.Resource.Service.exe and its runtime dependencies beside FinalAlert2YR.dat. When the service is absent, existing file lookup remains available. The service runs without a console window, is attached to a kill-on-close job, and exits when its input pipe closes. Only its two protocol handles are inherited. Responses are bounded and timed out after30 seconds; failures are reported in the editor log.

Editor HighPriority and ExtraDirectories overrides keep their existing precedence. Editor-only fa2path requests bypass the provider. For game resources the service is queried before the game-root/MIX fallback, so its own root-file policy is applied consistently to reads and existence checks. Positive providers are reported as non-MIX resources to theater detection. Private service diagnostics use ResourceService.log beside the service executable.

Both ExtMixLoader modes reuse the editor's existing decoded directories. Entries are selected highest-priority-first by ID; only archive-signature candidates are forwarded. The extended loader supplies file ranges, while the legacy loader supplies memory snapshots through its native file reader. No decoded entries are extracted into temporary disk files. Runtime package changes require resource reinitialization/editor restart, just like the existing resource caches.

The public ResourceWire.h specifies little-endian, packed KRS1 request/response frames. Reset supplies a UTF-8 resource root; MountRange supplies a physical file range and resource ID, or MountMemory supplies a candidate; FinishMounts completes a snapshot. Probe/Read take a logical resource name. Missing means use existing sources, Found means provider-selected data, Invalid means the selected source failed. No keys or private formats are described by this protocol.

Build FA2sp normally. This checkout was built with a v145 toolset override because v143 is not installed; the project retains its existing v143 default. Existing unit tests remain the repository's verification requirement; actual editor rendering must also be checked by the developer. FA2pp is unchanged.
