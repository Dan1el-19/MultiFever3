-- Teal type declarations for the C++ <-> Lua command bridge module (`require("mf3_native")`).
-- Every function never throws and returns `(result, err_msg)` (ENTRY.md §5 pkt 2).

local record mf3_native
  record PingInfo
    protocol: string
    paused: boolean
  end

  record ReplayJob
    job_id: integer
    tick: integer
    client_id: integer
    client_seq: integer
    acting_company_id: integer
    type_id: integer
    data: string
  end

  -- Encodes/decodes raw bytes as lowercase ASCII hex for IPC framing.
  hex_encode: function(bytes: string): string
  hex_decode: function(hex: string): string, string

  -- Verifies bridge presence and pins codec_version + schema_fingerprint.
  ping: function(codec_version: integer, schema_fingerprint: string): PingInfo, string

  -- Stages a canonical mf3_codec ApiCmd payload for the current thread's next CommandList::Add.
  stage_cmd: function(type_id: integer, payload: string): boolean, string

  -- Buffers a hover/drag build preview payload for the current thread without incrementing `staged`
  -- until CommandList::Add actually consumes it (for tools without builder.proposalPrepareForApply).
  stage_preview: function(type_id: integer, payload: string): boolean, string

  -- Clears any staged ApiCmd payload for the current thread.
  clear_stage: function(): boolean, string

  -- Polls the next queued remote ApiCmd job for role "sim" (always) or "gui" (only while paused).
  -- Returns `(nil, nil)` when no job is pending, `(job, nil)` on a job, or `(nil, err)` on failure.
  poll_replay: function(role: string): ReplayJob, string

  -- Reports replay completion for a dispatched job_id.
  ack_replay: function(job_id: integer, ok: boolean, detail: string): boolean, string

  -- Enters/exits/force-resets mf3::sync::ReplayScope on the current thread (needed for GUI-thread replay).
  begin_replay_scope: function(): boolean, string
  end_replay_scope: function(): boolean, string
  reset_replay_scope: function(): boolean, string

  -- Returns true while begin_replay_scope is balanced > 0 in this Lua state.
  in_replay_scope: function(): boolean

  -- Returns bridge diagnostic counters as a key=value string.
  status: function(): string, string

  -- Build-preview refusal switch (config `build_preview_refuse=1`) and the sync gate state in the bridge:
  -- session is "inactive" (no intercepting session), "intercept" or "resync" (world reload running).
  record RefuseState
    enabled: boolean
    session: string
  end
  refuse_state: function(): RefuseState, string

  -- Triggers a manual host resync, queries resync state, or injects a one-shot desync (requires resync_provider=1).
  trigger_resync: function(reason?: string): boolean, string
  resync_status: function(): string, string
  force_desync: function(): boolean, string
  -- Writes one diagnostic line (control characters become spaces, 400 characters max) to the bridge log.
  log_line: function(text: string): boolean, string
  -- Notifies native runtime that the local Lua world is closing / returning to menu.
  notify_world_exit: function(): boolean, string
  -- Reports whether config `build_native_forms=1` is enabled (D-166).
  build_native_forms_enabled: function(): boolean, string
end

return mf3_native
