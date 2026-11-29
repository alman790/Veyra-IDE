config = System.fetch_env!("VEYRA_AGENT_CONFIG")
File.mkdir_p!(Path.dirname(config))
File.chmod!(Path.dirname(config), 0o700)
Application.put_env(:beamcore, :config_dets_path, config)
Application.put_env(:beamcore, :mesh_enabled, System.get_env("VEYRA_MESH") == "true")
{:ok, _} = Application.ensure_all_started(:beamcore)
File.chmod!(config, 0o600)

if endpoint = System.get_env("VEYRA_LOCAL_ENDPOINT") do
  Beamcore.Config.put_provider("Veyra Qwen", %{
    "base_url" => endpoint,
    "default_model" => "veyra-qwen",
    "auth" => "bearer",
    "api_key" => System.fetch_env!("VEYRA_LOCAL_TOKEN")
  })

  if map_size(Beamcore.Config.list_providers()) == 1 do
    Beamcore.Config.set_active_provider("Veyra Qwen")

    for screen <- [:agent, :chat] do
      Beamcore.Config.set_active_provider(screen, "Veyra Qwen")
      Beamcore.Config.set_active_model(screen, "veyra-qwen")
    end
  end
end

theme_file = System.fetch_env!("VEYRA_THEME_FILE")

Task.start(fn ->
  poll = fn poll, previous ->
    case File.read(theme_file) do
      {:ok, key} when key != previous ->
        name = String.trim(key)
        theme = Enum.find(Beamcore.TUI.Theme.list_themes(), &(Atom.to_string(&1) == name))

        if theme do
          Beamcore.TUI.Theme.set_theme(theme)
          if pid = Process.whereis(ExRatatui.Server), do: send(pid, :veyra_theme_changed)
        end

        Process.sleep(500)
        poll.(poll, key)

      _ ->
        Process.sleep(500)
        poll.(poll, previous)
    end
  end

  poll.(poll, nil)
end)

Beamcore.Agent.main([])
