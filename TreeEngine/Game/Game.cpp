#include "pch.h"
#include "Game.h"
#include "UpscalerMath.h"
#include "StockRenderStates.h"
#include "SceneRoot.h"
#include "Tree.h"
#include "TreeModelGenerator.h"
#include "Primitive.h"
#include "GameLoader.h"
#include "RenderManager.h"
#include "InputManager.h"
#include "ThreadPool.h"
#include "SceneInstantiation.h"
#include "GltfModel.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <set>
#include <stdexcept>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "implot.h"
#include "DebugVectorEditor.h"
#include "Terrain.h"
#include "DebugObjectSelection.h"

using namespace DirectX;

#ifndef _XBOX_ONE
#ifndef WIN32
using namespace Windows::Graphics::Display;
#endif 
#endif 

#define D3D_DEBUG_INFO

extern Game* g_game;

std::wstring Wide(const std::string& value)
{
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.c_str(), -1, nullptr, 0);
    if (!count) throw std::runtime_error("Invalid UTF-8 path in render test request");
    std::vector<wchar_t> buffer(count);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.c_str(), -1, buffer.data(), count);
    return buffer.data();
}

namespace
{
    void ApplySceneCamera(const SceneData::SceneDefinition& scene, Player& player, double time)
    {
        const auto& keys = scene.cameraAnimation;
        if (keys.size() < 2) return;
        if (scene.cameraAnimationLoop && time >= 0)
            time = std::fmod(time, static_cast<double>(keys.back().time));
        size_t next = 1;
        while (next + 1 < keys.size() && keys[next].time < time) ++next;
        const size_t first = next - 1;
        const size_t previous = first > 0 ? first - 1 : (scene.cameraAnimationLoop && keys.size() > 2 ? keys.size() - 2 : first);
        const size_t following = next + 1 < keys.size() ? next + 1 : (scene.cameraAnimationLoop && keys.size() > 2 ? 1 : next);
        const float t = static_cast<float>((std::max)(0.0, (std::min)(1.0,
            (time - keys[first].time) / (keys[next].time - keys[first].time))));
        auto interpolate = [&](bool lookAt)
        {
            auto point = [&](size_t i) { return XMLoadFloat3(lookAt ? &keys[i].lookAt : &keys[i].position); };
            return XMVectorCatmullRom(point(previous), point(first), point(next), point(following), t);
        };
        const XMVECTOR position = interpolate(false);
        const XMVECTOR direction = interpolate(true);
        if (XMVectorGetX(XMVector3LengthSq(direction)) < 0.000001f) return;
        const XMVECTOR forward = XMVector3Normalize(direction);
        const XMVECTOR up = fabsf(XMVectorGetY(forward)) > 0.999f ? XMVectorSet(0, 0, 1, 0) : XMVectorSet(0, 1, 0, 0);
        const XMMATRIX view = XMMatrixLookToLH(position, forward, up);
        player.SetPosition(position);
        player.SetRotation(XMQuaternionRotationMatrix(XMMatrixTranspose(view)));
    }

    double ElapsedMs(std::chrono::steady_clock::time_point start)
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }

    std::wstring DebugUIFolder()
    {
        wchar_t path[32768] = {};
        DWORD count = GetEnvironmentVariableW(L"LOCALAPPDATA", path, _countof(path));
        if (!count || count >= _countof(path)) return {};
        std::wstring folder(path);
        folder += L"\\TreeEngine";
        CreateDirectoryW(folder.c_str(), nullptr);
        return folder;
    }

    void LoadDebugUIPreferences(Settings& settings)
    {
        const auto folder = DebugUIFolder();
        if (folder.empty()) return;
        std::ifstream file(folder + L"\\debug-ui.txt");
        int scale = 0, separate = 0;
        if (file >> scale >> separate && scale >= 0 && scale < 4 && (separate == 0 || separate == 1))
        {
            settings.m_debugUIScale = scale;
            settings.m_debugUISeparateWindow = separate != 0;
            auto readPlacement = [&file](Settings::DebugUIWindowPlacement& placement) {
                if (file >> placement.x >> placement.y >> placement.width >> placement.height)
                    placement.valid = placement.width >= 200 && placement.height >= 150;
            };
            readPlacement(settings.m_debugUIOverlayPlacement);
            readPlacement(settings.m_debugUISeparatePlacement);
            int antialiasing = 0;
            if (file >> antialiasing && antialiasing >= 0 && antialiasing <= static_cast<int>(Settings::Antialiasing::Dlss))
                settings.m_antialiasing = static_cast<Settings::Antialiasing>(antialiasing);
            float renderScale = 1;
            if (file >> renderScale && renderScale >= UpscalerMath::MinRenderScale && renderScale <= UpscalerMath::MaxRenderScale)
                settings.m_renderScale = renderScale;
        }
    }

    void SaveDebugUIPreferences(const Settings& settings)
    {
        const auto folder = DebugUIFolder();
        if (folder.empty()) return;
        std::ofstream file(folder + L"\\debug-ui.txt", std::ios::trunc);
        const auto& overlay = settings.m_debugUIOverlayPlacement;
        const auto& separateWindow = settings.m_debugUISeparatePlacement;
        file << settings.m_debugUIScale << ' ' << (settings.m_debugUISeparateWindow ? 1 : 0) << '\n'
            << overlay.x << ' ' << overlay.y << ' ' << overlay.width << ' ' << overlay.height << '\n'
            << separateWindow.x << ' ' << separateWindow.y << ' ' << separateWindow.width << ' ' << separateWindow.height << '\n'
            << static_cast<int>(settings.m_antialiasing) << '\n'
            << settings.m_renderScale << '\n';
    }

    std::string DebugRelativePath(const std::wstring& filename)
    {
        if (filename.empty()) return {};
        wchar_t executable[32768] = {};
        if (!GetModuleFileNameW(nullptr, executable, _countof(executable))) return SceneData::Utf8Path(filename);
        std::wstring root(executable);
        root.resize(root.find_last_of(L"\\/") + 1);
        wchar_t full[32768] = {};
        DWORD count = GetFullPathNameW(filename.c_str(), _countof(full), full, nullptr);
        if (!count || count >= _countof(full)) return SceneData::Utf8Path(filename);
        std::wstring absolute(full);
        for (auto& c : absolute) if (c == L'/') c = L'\\';
        for (auto& c : root) if (c == L'/') c = L'\\';
        if (_wcsnicmp(absolute.c_str(), root.c_str(), root.size()) == 0)
            return SceneData::Utf8Path(absolute.substr(root.size()));
        auto split = [](const std::wstring& value) {
            std::vector<std::wstring> parts;
            size_t start = 0;
            for (size_t i = 0; i <= value.size(); ++i)
                if (i == value.size() || value[i] == L'\\')
                {
                    if (i > start) parts.push_back(value.substr(start, i - start));
                    start = i + 1;
                }
            return parts;
        };
        const auto from = split(root), to = split(absolute);
        if (from.empty() || to.empty() || _wcsicmp(from[0].c_str(), to[0].c_str()) != 0)
            return SceneData::Utf8Path(to.empty() ? absolute : to.back());
        size_t common = 0;
        while (common < from.size() && common < to.size() && _wcsicmp(from[common].c_str(), to[common].c_str()) == 0)
            ++common;
        std::wstring relative;
        for (size_t i = common; i < from.size(); ++i) relative += L"..\\";
        for (size_t i = common; i < to.size(); ++i)
        {
            if (i > common) relative += L'\\';
            relative += to[i];
        }
        return SceneData::Utf8Path(relative);
    }

    std::string DebugRelativePath(const std::string& filename) { return DebugRelativePath(Wide(filename)); }

    ImVec2 DefaultSeparateUIPosition(const ImGuiViewport& main, float windowWidth)
    {
        const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int right = left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
        float x = main.Pos.x + main.Size.x + 24.0f;
        if (x + windowWidth > right)
        {
            const float toLeft = main.Pos.x - windowWidth - 24.0f;
            x = toLeft >= left ? toLeft : std::max(static_cast<float>(left), static_cast<float>(right) - windowWidth);
        }
        return ImVec2(x, main.Pos.y + 40.0f);
    }
}


Game::Game(IInputManager* inputMgr) : m_inputMgr(inputMgr)
{
    m_needsResize = false;
    m_nextScreenWidth = 0;
    m_nextScreenHeight = 0;
    m_renderToSharedTexture = false;
    m_settings.m_paused = false;
    m_settings.m_wireframe = false;
    m_showHelp = false;
    m_is12Driver = true;
    m_rotateLights = false;
    m_timeStart = 0;
    m_resetTree = true;
    m_settings.m_showShadowBuffer = false;
    m_settings.m_showPerfGraph = false;
    m_settings.m_showDebugUI = false;
    m_advanceScene = 0;
    m_advanceSceneAmount = 0;
    m_currentScene = 0;
    m_reloadDevice = false;
    m_renderPlatformDLL = nullptr;
    m_bDebugUIKeyCaptured = false;

    m_player = nullptr;
    m_threadPool = nullptr;
    assert(m_inputMgr);

    std::fill(std::begin(m_timeStamps), std::end(m_timeStamps), 0.0f);
    std::fill(std::begin(m_frameDurations), std::end(m_frameDurations), 0.0f);
    
}

void Game::UpdateViewMatrix()
{
}

Game::~Game()
{
    Cleanup();
    SafeDelete(&m_pScene);
    SafeDelete(&m_threadPool);
    SafeDelete(&m_player);
}


HRESULT Game::Initialize(bool renderToSharedTexture)
{
    m_renderToSharedTexture = renderToSharedTexture;
    LoadDebugUIPreferences(m_settings);
    const auto& placement = m_settings.m_debugUISeparateWindow
        ? m_settings.m_debugUISeparatePlacement : m_settings.m_debugUIOverlayPlacement;
    m_settings.m_debugUIResetLayout = !placement.valid;
    m_settings.m_debugUIApplySavedPlacement = placement.valid;


    // Rendering defaults
    m_renderManager.GetRenderData().frame = 0;
    m_renderManager.GetRenderData().projectionData.fov = XM_PIDIV4;
    m_renderManager.GetRenderData().projectionData.nearClippingPlane = .2f;
    m_renderManager.GetRenderData().projectionData.farClippingPlane = 30.0f;
    m_renderManager.GetRenderData().clearColor = XMFLOAT4(0, 0, 0, 0);

    GameCommon::SetContentFileRoot();

    // Init vertex/index buffer
    m_pScene = new SceneRoot();

    // Init scene bounds.
    // Estimatation.    
    // Ideally would loop through all world space vertices
    m_renderManager.GetRenderData().mSceneBounds.Center = XMFLOAT3(0.0f, 3.0f, 0.0f);
    m_renderManager.GetRenderData().mSceneBounds.Radius = 5; //sqrtf(5.0f*5.0f + 5.0f*5.0f);

    // Create player
    WorldObjectParams* playerParams = new WorldObjectParams(NullGeneratorType);
    //playerParams->position = XMFLOAT3(-4.0f, 1.5f, -4.0f);
    XMStoreFloat4(&playerParams->rotation, XMQuaternionRotationAxis(XMVectorSet(0, 1, 0, 1), XM_PIDIV4));
    m_player = new Player(playerParams);
    // The walk camera stands on the highest terrain under it. A scene without terrain has its ground at 0; off the
    // edge of a scene's terrain there is no ground (false), and the walker keeps the last height it stood on.
    m_player->SetGround([this](float x, float z, float& height)
    {
        bool terrain = false, found = false;
        if (m_pScene)
            for (WorldObject* object : m_pScene->Children())
            {
                if (object->GetObjectType() != ObjectType_Terrain)
                    continue;
                terrain = true;
                float y = 0;
                if (static_cast<Terrain*>(object)->HeightAt(x, z, y) && (!found || y > height))
                {
                    height = y;
                    found = true;
                }
            }
        if (!terrain)
            height = 0;
        return found || !terrain;
    });

    HRR(ReloadDevice());

    HRR(m_loader.InitializeScenes(SceneData::Utf8Path(GameCommon::GetContentFileRoot())));
    m_currentScene = 0;

    SceneRenderSettings sceneSettings = m_renderManager.GetSceneSettings();
    const auto loadStart = std::chrono::steady_clock::now();
    if (m_renderTestMode)
    {
        HRR(m_loader.Load(m_renderTestScene.c_str(), m_pScene, &sceneSettings, m_player, &m_gameData,
            &m_sceneDefinition, &m_sceneFilename));
    }
    else
    {
        HRR(m_loader.Load(m_currentScene, m_pScene, &sceneSettings, m_player, &m_gameData,
            &m_sceneDefinition, &m_sceneFilename));
    }
    m_sceneLoadTiming = {};
    m_sceneLoadTiming.definitionMs = ElapsedMs(loadStart);
    m_currentScene = m_loader.Catalog().FindPath(m_sceneFilename);
    m_sceneIsUser = m_currentScene >= 0 && m_loader.Catalog().Entries()[m_currentScene].user;
    m_sceneSelection = m_sceneFilename;
    m_renderManager.ApplySceneSettings(sceneSettings);
    // The startup scene's growth clock, as LoadScene sets it for later loads.
    ResetPlayerMovement();
    m_growthSpeed = m_sceneDefinition.growthSpeed;
    m_growthTime = m_growthLargest = m_sceneDefinition.growthStartTime;
    m_renderManager.GetRenderData().growthTime = static_cast<float>(m_growthTime);

#if defined(TREENGINE_WIN32)
    SetWindowText(m_hwnd, Wide(m_sceneDefinition.name).c_str());
#endif

    m_needsResize = true;

    // Create thread pool
    //may return 0 when not able to detect
    unsigned concurentThreadsSupported = std::thread::hardware_concurrency();
    // Keep render-test object updates ordered so shared instance data is repeatable;
    // performance runs measure with every core.
    m_workerThreadCount = m_renderTestMode && !m_renderTestAllCores ? 1 : (concurentThreadsSupported ? concurentThreadsSupported : 1);
    m_threadPool = new ThreadPool(m_workerThreadCount);

    return S_OK;
}

HRESULT Game::RefreshScenes()
{
    const HRESULT hr = m_loader.RefreshScenes();
    m_currentScene = m_sceneFilename.empty() ? -1 : m_loader.Catalog().FindPath(m_sceneFilename);
    if (FAILED(hr)) m_sceneError = m_loader.GetLastError();
    else m_sceneError.clear();
    return hr;
}

HRESULT Game::LoadScene(const std::string& name)
{
    DebugVectorEditor::Reset();
    m_debugUvEdits.clear();
    m_propTerrain = nullptr;
    m_selectedProp = -1;
    m_propStatus.clear();
    auto nextScene = std::make_unique<SceneRoot>();
    SceneRenderSettings nextSettings = m_renderManager.GetSceneSettings();
    GameData nextData;
    SceneData::SceneDefinition nextDefinition;
    std::string nextFilename;
    const auto oldPosition = m_player->GetPosition();
    const auto oldRotation = m_player->GetRotation();
    const auto loadStart = std::chrono::steady_clock::now();
    const HRESULT hr = m_loader.Load(name.c_str(), nextScene.get(), &nextSettings, m_player, &nextData,
        &nextDefinition, &nextFilename);
    const double definitionMs = ElapsedMs(loadStart);
    if (FAILED(hr))
    {
        m_player->SetPosition(oldPosition);
        m_player->SetRotation(oldRotation);
        m_sceneError = m_loader.GetLastError();
        return hr;
    }
    m_renderManager.GetRenderData().selection.Invalidate(true);
    m_renderManager.GetRenderData().highlights.clear();
    m_pScene->DeleteAllChildren();
    m_renderManager.UninitGameLevelGraphics();
    delete m_pScene;
    m_pScene = nextScene.release();
    m_sceneDefinition = std::move(nextDefinition);
    m_sceneFilename = std::move(nextFilename);
    m_currentScene = m_loader.Catalog().FindPath(m_sceneFilename);
    m_sceneSelection = m_sceneFilename;
    m_sceneIsUser = m_currentScene >= 0 && m_loader.Catalog().Entries()[m_currentScene].user;
    m_gameData = nextData;
    m_sceneLoadTiming = {};
    m_sceneLoadTiming.definitionMs = definitionMs;
    m_renderManager.ApplySceneSettings(nextSettings);
    m_renderManager.GetRenderData().time = 0;
    m_renderManager.GetRenderData().normalAnimationTime = 0;
    m_timeStart = 0;
    m_timeCurrent = 0;
    m_timeLargest = 0;
    ResetPlayerMovement();
    m_growthSpeed = m_sceneDefinition.growthSpeed;
    m_growthTime = m_growthLargest = m_sceneDefinition.growthStartTime;
    m_renderManager.GetRenderData().growthTime = static_cast<float>(m_growthTime);
    m_growthPaused = false;
    m_settings.m_buffersInUse = 0;
    m_resetTree = true;
    m_needsResize = true;
    m_sceneError.clear();
    m_sceneStatus = "Loaded " + m_sceneFilename.substr(m_sceneFilename.find_last_of("\\/") + 1);

#if defined(TREENGINE_WIN32)
    SetWindowText(m_hwnd, Wide(m_sceneDefinition.name).c_str());
#endif

    return S_OK;
}

HRESULT Game::SaveScene(const std::string& displayName, const std::string& filenameStem, bool overwrite)
{
#if defined(TREENGINE_WIN32)
    try
    {
        const bool saveAs = !displayName.empty() || !filenameStem.empty();
        if (saveAs && (displayName.empty() || filenameStem.empty()))
            throw std::runtime_error("Save As requires both a display name and a filename");
        if (!saveAs && !m_sceneIsUser)
            throw std::runtime_error("Built-in or external scenes must be saved with Save As");
        const auto target = saveAs ? m_loader.Catalog().UserFilename(filenameStem) : m_sceneFilename;
        auto captured = CaptureScene(m_sceneDefinition, *m_pScene, m_renderManager.GetSceneSettings(),
            *m_player, m_gameData, m_sceneFilename, target);
        if (saveAs)
        {
            captured.name = displayName;
            captured.id = filenameStem;
        }
        SceneData::SerializeScene(captured);
        m_loader.Catalog().CheckUserIdentity(captured.id, target);
        m_loader.Catalog().EnsureUserDirectory();
        SceneData::WriteScene(captured, target, overwrite);
        m_sceneDefinition = std::move(captured);
        m_sceneFilename = target;
        m_sceneIsUser = true;
        const HRESULT refresh = RefreshScenes();
        m_sceneSelection = target;
        m_sceneStatus = "Saved " + target.substr(target.find_last_of("\\/") + 1);
        if (FAILED(refresh) || m_currentScene < 0)
        {
            m_sceneError = "Scene was saved to " + target + ", but could not be rediscovered. Check the discovery diagnostics.";
            OutputDebugStringA((m_sceneError + "\n").c_str());
            return S_FALSE;
        }
        return S_OK;
    }
    catch (const std::exception& error)
    {
        m_sceneError = error.what();
        OutputDebugStringA((m_sceneError + "\n").c_str());
        return E_FAIL;
    }
#else
    m_sceneError = "Scene saving is supported by the desktop application only.";
    OutputDebugStringA((m_sceneError + "\n").c_str());
    return E_NOTIMPL;
#endif
}


HRESULT Game::Cleanup()
{
    if (!m_renderTestMode) SaveDebugUIPreferences(m_settings);
    if (m_pScene)
    {
        m_pScene->CleanUpDeviceObjects();
        SafeDelete(&m_pScene);
    }

    m_renderManager.UninitDevice();

    return S_OK;
}

void Game::ResetDebugUI()
{
    m_settings.m_debugUIScale = 0;
    m_settings.m_debugUISeparateWindow = false;
    m_settings.m_debugUIResetLayout = true;
    m_settings.m_debugUIApplySavedPlacement = false;
    m_settings.m_debugUIOverlayPlacement = {};
    m_settings.m_debugUISeparatePlacement = {};
    m_settings.m_showDebugUI = true;
    SaveDebugUIPreferences(m_settings);
}

HRESULT Game::ReloadDevice()
{
    HRESULT hr = S_OK;
    bool firstTimeLoad = m_renderPlatformDLL == nullptr;

    // Clear old stuff
    if (m_renderPlatformDLL)
    {
        if (m_pScene)
        {
            m_pScene->CleanUpDeviceObjects();
        }

        m_renderManager.UninitGameLevelGraphics();

        m_renderManager.UninitDevice();

#if defined(TREENGINE_WIN32)
        m_renderManager.GetPlatform()->SetWindow(nullptr);
#else
        m_renderManager.GetPlatform()->SetWindow(nullptr, m_logicalDpi);
#endif

        FreeLibrary(m_renderPlatformDLL);
        m_renderPlatformDLL = nullptr;

    }

    const wchar_t* dllFilename =
#if defined(_TREE_CLASSIC)
        L"RenderPlatform12.dll";
        m_renderPlatformDLL = ::LoadLibrary(dllFilename);
#elif defined(TREE_XBOX)
        L"RenderPlatform12Xbox.dll";
        m_renderPlatformDLL = ::LoadLibrary(dllFilename);
#else
        m_is12Driver ? L"RenderPlatform12UWP.dll" : L"RenderPlatform11UWP.dll";
        m_renderPlatformDLL = ::LoadPackagedLibrary(dllFilename, 0);
#endif

    assert(m_renderPlatformDLL != nullptr);

    m_renderManager.SetDebugUI(this);
    m_renderManager.SetSettings(&m_settings);

    m_renderManager.SetPlatform(m_renderPlatformDLL); // Set this last

#if defined(TREENGINE_WIN32)
    m_renderManager.GetPlatform()->SetWindow(m_hwnd);
#else
    m_renderManager.GetPlatform()->SetWindow(m_window.Get(), m_logicalDpi);
#endif


    m_renderManager.InitDevice();

    m_needsResize = true;

    if (m_pScene)
    {
        if (m_needsResize)
        {
            m_renderManager.OnResize(m_nextScreenWidth, m_nextScreenHeight, m_renderToSharedTexture/*, this*/);
            m_needsResize = false;
        }

        // Init render manager
        hr = m_renderManager.InitGameLevelGraphics(m_pScene->GetMaxInstances(), m_gameData.useShadowMaps, *m_pScene);
        assert(SUCCEEDED(hr));

        // Init new stuff
        hr = m_pScene->InitGraphics(m_renderManager);
        assert(SUCCEEDED(hr));
    }

    return hr;
}

HRESULT Game::Regenerate()
{
    HRESULT hr = S_OK;
    auto& profile = m_renderManager.GetRenderData().loadProfile;
    profile.scopes.clear();
    profile.enabled = m_renderManager.GetRenderData().profile.enabled;
    struct StopProfiling
    {
        SceneLoadProfile& profile;
        ~StopProfiling()
        {
            profile.enabled = false;
        }
    } stopProfiling{ profile };

    // Clear old stuff
    auto start = std::chrono::steady_clock::now();
    m_pScene->CleanUpDeviceObjects();
    m_renderManager.UninitGameLevelGraphics();
    double graphicsMs = ElapsedMs(start);

    start = std::chrono::steady_clock::now();
    m_loader.Regenerate(m_pScene, &profile);
    const double generationMs = ElapsedMs(start);

    // Init render manager
    start = std::chrono::steady_clock::now();
    HRR(m_renderManager.InitGameLevelGraphics(m_pScene->GetMaxInstances(), m_gameData.useShadowMaps, *m_pScene));

    // Init new stuff
    HRR(m_pScene->InitGraphics(m_renderManager));
    HRR(m_renderManager.FinalizeOpacityMicromaps());
    HRR(m_renderManager.FinalizeTerrainLayers());
    graphicsMs += ElapsedMs(start);

    // The first regenerate after a load completes it; later ones (edits, device reloads) are not loads.
    if (!m_sceneLoadTiming.complete)
    {
        m_sceneLoadTiming.generationMs = generationMs;
        m_sceneLoadTiming.graphicsMs = graphicsMs;
        m_sceneLoadTiming.complete = true;
    }
    return S_OK;
}

void Game::OnMouseMove(int dx, int dy)
{
    if (MouseLookActive() && m_player)
        m_player->AddLook(dx * MouseRadiansPerCount, dy * MouseRadiansPerCount);
}

void Game::OnMouseWheel(int delta)
{
    // Each notch sets Shift's fly boost one step, within 1x to 10x.
    if (MouseLookActive() && m_player)
        m_player->SetFlyBoost(m_player->GetFlyBoost() + delta / 120.0f);
}

bool Game::HasCameraAnimation() const
{
    return m_sceneDefinition.cameraAnimation.size() >= 2;
}

// A new scene starts the user on foot, or flying where the scene animates the camera (the walk camera would pull an
// animated or captured camera to the ground; captures never move the player, so their cameras are untouched).
void Game::ResetPlayerMovement()
{
    m_player->ResetMovement(HasCameraAnimation() ? Player::Mode::Fly : Player::Mode::Walk);
}

void Game::ConfigureRenderTest(const std::string& sceneName, bool rayTracing, bool postProcessing, bool profile, bool showShadowBuffer)
{
    m_renderTestMode = true;
    m_settings.m_upscalerFrameTimeMs = 1000.0f / 60.0f;
    m_renderManager.GetRenderData().profile.enabled = profile;
    m_renderTestScene = sceneName;
    m_settings.m_dxrEnabled = rayTracing;
    m_renderManager.GetRenderData().enablePostProcessing = postProcessing;
    m_settings.m_showDebugUI = false;
    m_settings.m_showPerfGraph = false;
    m_settings.m_showShadowBuffer = showShadowBuffer;
    m_settings.m_wireframe = false;
    m_rotateLights = false;
    m_showHelp = false;
}

HRESULT Game::RenderTestFrame(double simulationTime, const std::wstring& captureFilename, bool overrideSceneCamera,
    double growthTime)
{
    if (!m_renderTestMode || !std::isfinite(simulationTime) || simulationTime < 0) return E_INVALIDARG;
    if (m_needsResize)
    {
        HRR(m_renderManager.OnResize(m_nextScreenWidth, m_nextScreenHeight, false));
        m_needsResize = false;
    }
    if (m_resetTree)
    {
        HRR(Regenerate());
        m_resetTree = false;
    }

    PIXBeginEvent(TREE_COLOR_DRAW_TEXT, L"Render regression frame");
    auto& renderData = m_renderManager.GetRenderData();
    renderData.time = static_cast<float>(simulationTime);
    m_growthTime = growthTime >= 0 ? growthTime : m_sceneDefinition.growthStartTime + simulationTime * m_sceneDefinition.growthSpeed;
    m_growthLargest = __max(m_growthLargest, m_growthTime);
    renderData.growthTime = static_cast<float>(m_growthTime);
    renderData.normalAnimationTime = static_cast<float>(simulationTime * m_settings.m_waterMotionSpeed);
    renderData.frame++;
    m_timeCurrent = simulationTime;
    m_timeLargest = __max(m_timeLargest, simulationTime);
    if (!overrideSceneCamera) ApplySceneCamera(m_sceneDefinition, *m_player, simulationTime);
    XMStoreFloat4x4(&renderData.view, m_player->GetViewMatrix());
    renderData.eyePos = m_player->GetEyePosition();
    HRR(m_renderManager.BeginNewFrame());
    HRR(m_pScene->Update(m_renderManager, *m_threadPool, true));
    HRR(m_renderManager.EndFrame());
    m_settings.m_captureFilename = captureFilename;
    m_settings.m_captureResult = captureFilename.empty() ? S_OK : E_PENDING;
    ComputeGPU();
    Render(false);
    if (FAILED(m_settings.m_deviceRemoved))
        return m_settings.m_deviceRemoved;
    return m_settings.m_captureResult;
}

void Game::Update(DX::StepTimer const& timer)
{
    PIXScopedEvent(TREE_COLOR_DRAW_TEXT, L"Update");

    // Update frame duration circular array
    m_timeStamps[m_timestampIndex] = timer.GetTotalSeconds();

    float frameDuration = static_cast<float>(timer.GetElapsedSeconds() * 1000.0); // Convert to milliseconds
    m_frameDurations[m_timestampIndex] = frameDuration;
    m_timestampIndex = (m_timestampIndex + 1) % FRAME_DURATION_HISTORY_SIZE;

    // Reset stats
    for (int i = 0; i < MAX_FRAME_STAT; i++)
    {
        m_renderManager.GetRenderData().frameStats[i].stat = 0;
    }

    m_renderManager.GetRenderData().frame++;

    if (m_reloadDevice)
    {
        HR(ReloadDevice());
        m_reloadDevice = false;
    }

    m_renderManager.GetRenderData().frameStats[DRIVER_12_STAT].stat = m_is12Driver;

    if (m_needsResize)
    {
        m_renderManager.OnResize(m_nextScreenWidth, m_nextScreenHeight, m_renderToSharedTexture/*, this*/);
        m_needsResize = false;
    }

    if (m_sceneRefreshRequested)
    {
        RefreshScenes();
        m_sceneRefreshRequested = false;
    }
    if (!m_sceneLoadRequest.empty())
    {
        LoadScene(m_sceneLoadRequest);
        m_sceneLoadRequest.clear();
    }
    if (m_sceneSaveRequested)
    {
        SaveScene(m_sceneSaveAs ? m_pendingSaveName : std::string(),
            m_sceneSaveAs ? m_pendingSaveStem : std::string(), m_sceneSaveOverwrite);
        m_sceneSaveRequested = false;
    }
    if (m_advanceScene)
    {
        const int count = m_loader.GetNumScenes();
        if (count > 0)
        {
            int nextSceneIndex = (m_currentScene + m_advanceSceneAmount) % count;
            if (nextSceneIndex < 0) nextSceneIndex += count;
            LoadScene(m_loader.Catalog().Entries()[nextSceneIndex].Key());
        }
        else m_sceneError = "No valid scenes are available. Refresh after adding a scene file.";
        m_advanceScene = false;
        m_advanceSceneAmount = 0;
    }

    // Rebuild tree if necessary
    if (m_resetTree)
    {
        HR(Regenerate());
        m_resetTree = false;
    }

    // Update our time
    if (m_timeStart == 0)
    {
        // A full restart (scene load, Shift+0): scene time from 0, growth from the scene's start.
        m_timeStart = timer.GetTotalSeconds();
        m_timeCurrent = 0;
        m_timeLargest = 0;
        m_growthTime = m_growthLargest = m_sceneDefinition.growthStartTime;
    }
    else if (!m_settings.m_paused)
    {
        m_timeCurrent += timer.GetElapsedSeconds();
        m_timeLargest = __max(m_timeLargest, m_timeCurrent);
        m_renderManager.GetRenderData().normalAnimationTime +=
            static_cast<float>(timer.GetElapsedSeconds()) * m_settings.m_waterMotionSpeed;
        if (!m_growthPaused)
            m_growthTime += timer.GetElapsedSeconds() * m_growthSpeed;
    }
    if (m_restartGrowth)
    {
        // Key 0: plants grow again from nothing; the camera path, tides and the rest keep their time.
        m_growthTime = m_growthLargest = 0;
        m_restartGrowth = false;
    }
    m_growthLargest = __max(m_growthLargest, m_growthTime);
    m_renderManager.GetRenderData().time = (float)m_timeCurrent;
    m_renderManager.GetRenderData().growthTime = (float)m_growthTime;


    if (!m_settings.m_paused && m_rotateLights)
    {
        // Light rotation
        XMVECTOR quat = XMQuaternionRotationNormal(XMVectorSet(0.0f, 1.0f, 0.0f, 1.f), 0.05f); //m_timeCurrent / 1000

        XMVECTOR vec = XMLoadFloat3(&m_renderManager.GetRenderData().dirLights[0].Direction);
        vec = XMVector3Rotate(vec, quat);
        XMStoreFloat3(&m_renderManager.GetRenderData().dirLights[0].Direction, vec);
        auto& renderData = m_renderManager.GetRenderData();
        if (renderData.shadowLightPositionOverride)
        {
            XMVECTOR center = XMLoadFloat3(&renderData.mSceneBounds.Center);
            XMVECTOR offset = XMLoadFloat3(&renderData.shadowLightPosition) - center;
            XMStoreFloat3(&renderData.shadowLightPosition, center + XMVector3Rotate(offset, quat));
        }
    }

    auto& profile = m_renderManager.GetRenderData().profile;
    if (profile.valid)
        m_lastProfile = profile;
    // UI changes take effect at the next frame boundary, never between timestamp queries.
    profile.enabled = m_profilingEnabled;
    HR(m_renderManager.BeginNewFrame());

    // Compute per-frame values
    HR(m_pScene->Update(m_renderManager, *m_threadPool));

    // An animated camera follows its path; otherwise (or paused) the user moves it.
    if (!m_settings.m_paused && HasCameraAnimation())
    {
        ApplySceneCamera(m_sceneDefinition, *m_player, m_timeCurrent);
        m_player->ClearLook();      // The path has the view; looking resumes from where it is when paused.
    }
    else
        m_player->Update(timer, &m_renderManager.GetRenderData());

    HR(m_renderManager.EndFrame());

}


#define STR(str) #str

const char s_szObjectTypeNames[ObjectType_MAX + 1][32] =
{
    STR(ObjectType_World),
    STR(ObjectType_Primitive),
    STR(ObjectType_Tree),
    STR(ObjectType_Graph),
    STR(ObjectType_Model),
    STR(ObjectType_Terrain),
};

const char s_szPrimitiveTypeNames[PrimitiveType_MAX + 1][32] =
{
    STR(PrimitiveType_Box),
    STR(PrimitiveType_Cylinder),
    STR(PrimitiveType_CylinderLD),
    STR(PrimitiveType_CylinderHD),
    STR(PrimitiveType_FSQuad),
    STR(PrimitiveType_SkinnedCylinder),
    STR(PrimitiveType_Sprite),
    STR(PrimitiveType_Sphere),
};

const char* GeneratorTypeName(GeneratorType type)
{
    switch (type)
    {
    case NullGeneratorType: return "None";
    case PrimitiveGeneratorType: return "Primitive";
    case FixedTreeGeneratorType: return "Fixed tree";
    case LSystemGeneratorType: return "L-system";
    case GraphGeneratorType: return "Graph";
    case ModelGeneratorType: return "glTF model";
    case TerrainGeneratorType: return "Terrain";
    }
    return "Unknown";
}

void ShowMaterialVector(const char* label, const XMFLOAT4& value)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextUnformatted(label);
    ImGui::TableSetColumnIndex(1);
    DebugVectorEditor::ReadOnly(label, &value.x, 4);
}

void ShowProperty(const char* label, const std::string& value)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextUnformatted(label);
    ImGui::TableSetColumnIndex(1);
    ImGui::TextWrapped("%s", value.c_str());
}

void ShowShaderMaterialDetails(const ShaderMaterial& material)
{
    if (!ImGui::BeginTable("Shader material", 2, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg)) return;
    ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 190);
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
    ShowMaterialVector("Ambient (0.15 x base color)", material.Ambient);
    ShowMaterialVector("Base color", material.Diffuse);
    ShowMaterialVector("Flags (blend, texture, clip, unlit)", material.flags);
    ShowMaterialVector("Base UV matrix row 0", material.uvTransformRow0[BaseColorTextureRole]);
    ShowMaterialVector("Base UV matrix row 1", material.uvTransformRow1[BaseColorTextureRole]);
    ShowMaterialVector("Unused, metallic, roughness, specular", material.specularParams);
    ShowMaterialVector("Specular color", material.specularColor);
    ShowMaterialVector("Specular textures", material.specularTextures);
    ShowMaterialVector("Normal texture and scale", material.normalTextures);
    ShowMaterialVector("Metallic-roughness texture", material.metallicRoughnessTextures);
    ImGui::EndTable();
}

float ScrollingTableHeight(size_t rows)
{
    const float lineHeight = ImGui::GetTextLineHeightWithSpacing();
    return lineHeight * static_cast<float>(std::min<size_t>(rows + 1, 8))
        + ImGui::GetStyle().ScrollbarSize + 8.0f;
}

void ShowGltfInspector(const GltfAsset& asset, RenderManager& renderer)
{
    ImGuiStorage* selection = ImGui::GetStateStorage();
    const ImGuiID meshSelection = ImGui::GetID("Selected glTF mesh");
    const ImGuiID partSelection = ImGui::GetID("Selected glTF part");
    const ImGuiID materialSelection = ImGui::GetID("Selected glTF material");
    if (ImGui::BeginTable("glTF overview", 2, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg))
    {
        ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 180);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
        ShowProperty("Source", DebugRelativePath(asset.sourceFilename));
        ShowProperty("Rendered parts", std::to_string(asset.renderParts.size()));
        ShowProperty("Source meshes", std::to_string(asset.meshes.size()));
        ShowProperty("Textures", std::to_string(asset.textures.size()));
        char bounds[180] = {};
        snprintf(bounds, sizeof(bounds), "(%.3f, %.3f, %.3f) to (%.3f, %.3f, %.3f)",
            asset.boundsMin.x, asset.boundsMin.y, asset.boundsMin.z,
            asset.boundsMax.x, asset.boundsMax.y, asset.boundsMax.z);
        ShowProperty("Model bounds", bounds);
        ImGui::EndTable();
    }
    if (ImGui::TreeNode("Meshes"))
    {
        size_t selectedMesh = static_cast<size_t>(selection->GetInt(meshSelection, 0));
        size_t selectedPart = static_cast<size_t>(selection->GetInt(partSelection, 0));
        if (ImGui::BeginTable("Mesh list", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit,
            ImVec2(0, ScrollingTableHeight(asset.meshes.size()))))
        {
            ImGui::TableSetupColumn("Source mesh");
            ImGui::TableSetupColumn("Primitives");
            ImGui::TableSetupColumn("Instances");
            ImGui::TableSetupColumn("Source vertices");
            ImGui::TableSetupColumn("Source triangles");
            ImGui::TableHeadersRow();
            for (const auto& mesh : asset.meshes)
            {
                if (mesh.name.empty()) continue;
                std::set<size_t> nodes;
                std::set<size_t> sourcePrimitives;
                size_t vertices = 0, triangles = 0;
                for (const auto& part : asset.renderParts)
                    if (part.meshIndex == mesh.sourceIndex)
                    {
                        nodes.insert(part.nodeIndex);
                        if (sourcePrimitives.insert(part.sourcePrimitiveIndex).second)
                        {
                            const auto& primitive = asset.primitives[part.primitiveIndex];
                            vertices += primitive.sourceVertexCount;
                            triangles += primitive.sourceIndexCount / 3;
                        }
                    }
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::PushID(static_cast<int>(mesh.sourceIndex));
                if (ImGui::Selectable(mesh.name.c_str(), selectedMesh == mesh.sourceIndex, ImGuiSelectableFlags_SpanAllColumns))
                {
                    selectedMesh = mesh.sourceIndex;
                    selection->SetInt(meshSelection, static_cast<int>(selectedMesh));
                }
                ImGui::PopID();
                ImGui::TableSetColumnIndex(1); ImGui::Text("%zu", sourcePrimitives.size());
                ImGui::TableSetColumnIndex(2); ImGui::Text("%zu", nodes.size());
                ImGui::TableSetColumnIndex(3); ImGui::Text("%zu", vertices);
                ImGui::TableSetColumnIndex(4); ImGui::Text("%zu", triangles);
            }
            ImGui::EndTable();
        }
        if (selectedMesh >= asset.meshes.size() || asset.meshes[selectedMesh].name.empty())
            for (size_t i = 0; i < asset.meshes.size(); ++i)
                if (!asset.meshes[i].name.empty()) { selectedMesh = i; break; }
        if (selectedMesh < asset.meshes.size() && !asset.meshes[selectedMesh].name.empty())
        {
            ImGui::Text("%s: primitives and placed instances", asset.meshes[selectedMesh].name.c_str());
            const size_t partRows = static_cast<size_t>(std::count_if(asset.renderParts.begin(), asset.renderParts.end(),
                [selectedMesh](const GltfRenderPart& part) { return part.meshIndex == selectedMesh; }));
            if (ImGui::BeginTable("Mesh details", 9, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit,
                ImVec2(0, ScrollingTableHeight(partRows))))
            {
                const char* headings[] = { "Primitive", "Node", "Material", "Attributes", "Source V/I/T", "Rendered V/I/T", "Vertex offset", "Index offset", "Node translation" };
                for (const char* heading : headings) ImGui::TableSetupColumn(heading);
                ImGui::TableHeadersRow();
                for (size_t partIndex = 0; partIndex < asset.renderParts.size(); ++partIndex)
                {
                    const auto& part = asset.renderParts[partIndex];
                    if (part.meshIndex != selectedMesh) continue;
                    const auto& primitive = asset.primitives[part.primitiveIndex];
                    const auto& offsets = primitive.bufferOffsets;
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); ImGui::Text("%zu", part.sourcePrimitiveIndex);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::PushID(static_cast<int>(partIndex));
                    if (ImGui::Selectable(part.nodeName.c_str(), selectedPart == partIndex))
                    {
                        selectedPart = partIndex;
                        selection->SetInt(partSelection, static_cast<int>(selectedPart));
                    }
                    ImGui::PopID();
                    ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(asset.materials[part.materialIndex].name.c_str());
                    ImGui::TableSetColumnIndex(3); ImGui::Text("P %s %s %s", primitive.hasNormals ? "N" : "N*", primitive.hasTexcoords ? "UV" : "UV*", primitive.hasTangents ? "T" : "T*");
                    ImGui::TableSetColumnIndex(4); ImGui::Text("%zu / %zu / %zu", primitive.sourceVertexCount, primitive.sourceIndexCount, primitive.sourceIndexCount / 3);
                    ImGui::TableSetColumnIndex(5); ImGui::Text("%zu / %zu / %zu", primitive.vertices.size(), primitive.indices.size(), primitive.indices.size() / 3);
                    ImGui::TableSetColumnIndex(6); ImGui::Text("%u", offsets.VertexOffset);
                    ImGui::TableSetColumnIndex(7); ImGui::Text("%u", offsets.IndexOffset);
                    ImGui::TableSetColumnIndex(8); ImGui::Text("(%.2f, %.2f, %.2f)", part.transform._41, part.transform._42, part.transform._43);
                }
                ImGui::EndTable();
            }
            if (selectedPart < asset.renderParts.size() && asset.renderParts[selectedPart].meshIndex == selectedMesh)
            {
                const auto& transform = asset.renderParts[selectedPart].transform;
                ImGui::Text("%s: converted node transform", asset.renderParts[selectedPart].nodeName.c_str());
                if (ImGui::BeginTable("Node transform", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg))
                {
                    const float* values = &transform._11;
                    for (int row = 0; row < 4; ++row)
                    {
                        ImGui::TableNextRow();
                        for (int column = 0; column < 4; ++column)
                        {
                            ImGui::TableSetColumnIndex(column);
                            ImGui::Text("%.4f", values[row * 4 + column]);
                        }
                    }
                    ImGui::EndTable();
                }
            }
            ImGui::TextDisabled("* generated or absent in source. Node translation uses the converted glTF transform.");
        }
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Materials"))
    {
        size_t selectedMaterial = static_cast<size_t>(selection->GetInt(materialSelection, 0));
        if (selectedMaterial >= asset.materials.size()) selectedMaterial = 0;
        if (ImGui::BeginTable("Material list", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit,
            ImVec2(0, ScrollingTableHeight(asset.materials.size()))))
        {
            const char* headings[] = { "Material", "Base color", "Metallic", "Roughness", "Specular", "Alpha" };
            for (const char* heading : headings) ImGui::TableSetupColumn(heading);
            ImGui::TableHeadersRow();
            for (size_t i = 0; i < asset.materials.size(); ++i)
            {
                const auto& material = asset.materials[i];
                const auto& shader = material.shaderMaterial;
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::Selectable(material.name.c_str(), selectedMaterial == i, ImGuiSelectableFlags_SpanAllColumns))
                {
                    selectedMaterial = i;
                    selection->SetInt(materialSelection, static_cast<int>(i));
                }
                ImGui::PopID();
                ImGui::TableSetColumnIndex(1); ImGui::Text("%.2f, %.2f, %.2f, %.2f", shader.Diffuse.x, shader.Diffuse.y, shader.Diffuse.z, shader.Diffuse.w);
                ImGui::TableSetColumnIndex(2); ImGui::Text("%.3f", shader.specularParams.y);
                ImGui::TableSetColumnIndex(3); ImGui::Text("%.3f", shader.specularParams.z);
                ImGui::TableSetColumnIndex(4); ImGui::Text("%.3f", shader.specularParams.w);
                ImGui::TableSetColumnIndex(5); ImGui::TextUnformatted(material.alphaBlend ? "Blend" : material.alphaMask ? "Mask" : "Opaque");
            }
            ImGui::EndTable();
        }
        if (!asset.materials.empty())
        {
            const auto& material = asset.materials[selectedMaterial];
            const auto& shader = material.shaderMaterial;
            ImGui::Text("%s: properties", material.name.c_str());
            if (ImGui::BeginTable("Material properties", 2, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg))
            {
                ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 180);
                ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
                ShowMaterialVector("Base color", shader.Diffuse);
                ShowProperty("Metallic factor", std::to_string(shader.specularParams.y));
                ShowProperty("Roughness factor", std::to_string(shader.specularParams.z));
                ShowProperty("Specular factor", std::to_string(shader.specularParams.w));
                ShowProperty("IOR", std::to_string(shader.opticalParams.x));
                ShowProperty("Transmission factor", std::to_string(shader.opticalParams.y));
                ShowMaterialVector("Specular color", shader.specularColor);
                ShowProperty("Normal scale", std::to_string(shader.normalTextures.y));
                ShowProperty("Alpha mode", material.alphaBlend ? "Blend" : material.alphaMask ? "Mask" : "Opaque");
                if (material.alphaMask) ShowProperty("Alpha cutoff", std::to_string(material.alphaCutoff));
                ShowProperty("Double sided", material.doubleSided ? "Yes" : "No");
                ShowProperty("Unlit", material.unlit ? "Yes" : "No");
                ImGui::EndTable();
            }
            struct TextureRole { const char* name; int index; bool wrap; };
            const TextureRole roles[] = {
                { "Base color", material.textureIndex, material.wrapTexture },
                { "Metallic-roughness", material.metallicRoughnessTextureIndex, shader.metallicRoughnessTextures.y == 0 },
                { "Normal", material.normalTextureIndex, shader.normalTextures.z == 0 },
                { "Specular strength", material.specularTextureIndex, shader.specularTextures.z == 0 },
                { "Specular color", material.specularColorTextureIndex, shader.specularTextures.w == 0 }
            };
            size_t textureRows = 0, previewRows = 0;
            for (const auto& role : roles)
                if (role.index >= 0)
                {
                    ++textureRows;
                    if (asset.textures[role.index].origin != GltfTextureSource::Origin::ExternalFile)
                        ++previewRows;
                }
            const float textureHeight = ScrollingTableHeight(textureRows) + 72.0f * previewRows;
            if (ImGui::BeginTable("Material textures", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollX | ImGuiTableFlags_SizingFixedFit,
                ImVec2(0, textureHeight)))
            {
                const char* headings[] = { "Role", "Image", "Source", "MIME", "Color space", "Sampler" };
                for (const char* heading : headings) ImGui::TableSetupColumn(heading);
                ImGui::TableHeadersRow();
                for (const auto& role : roles)
                {
                    if (role.index < 0) continue;
                    const auto& texture = asset.textures[role.index];
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(role.name);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextUnformatted(texture.name.c_str());
                    if (texture.origin != GltfTextureSource::Origin::ExternalFile)
                    {
                        LoadedTexture* loaded = renderer.FindLoadedGltfTexture(texture);
                        uint64_t previewId = 0;
                        UINT width = 0, height = 0;
                        if (loaded && SUCCEEDED(renderer.GetPlatform()->GetDebugTexturePreview(loaded, &previewId, &width, &height)))
                        {
                            const float thumbnailScale = 72.0f / static_cast<float>(std::max(width, height));
                            ImGui::Image(previewId, ImVec2(width * thumbnailScale, height * thumbnailScale));
                            ImGui::Text("%u x %u", width, height);
                        }
                    }
                    ImGui::TableSetColumnIndex(2);
                    const char* origin = texture.origin == GltfTextureSource::Origin::DataUri ? "Data URI" : texture.origin == GltfTextureSource::Origin::BufferView ? "GLB buffer" : "External";
                    ImGui::TextUnformatted(origin);
                    if (texture.origin == GltfTextureSource::Origin::ExternalFile)
                        ImGui::TextWrapped("%s", DebugRelativePath(texture.filename).c_str());
                    ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(texture.mimeType.empty() ? "-" : texture.mimeType.c_str());
                    ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(texture.colorSpace == 2 ? "sRGB" : "Linear");
                    ImGui::TableSetColumnIndex(5); ImGui::TextUnformatted(role.wrap ? "Repeat / linear" : "Clamp / linear");
                }
                ImGui::EndTable();
            }
        }
        ImGui::TreePop();
    }
}

int Game::RuleTextEditCallback(ImGuiInputTextCallbackData* data)
{
    if (g_game)
    {
        g_game->m_resetTree = true;

        *((string*)data->UserData) = data->Buf;
    }
    return 0;
}



// The roads file's props: the one picked by clicking it, moved with the position gizmo (it stays on the ground)
// and turned by its heading, or removed; and saving the edits into the roads file.
void Game::ShowPropEditor(Terrain& terrain, const std::string& prefix)
{
    const auto& props = terrain.RoadNetwork().props;
    if (props.empty())
        return;
    if (!ImGui::TreeNodeEx("Props", ImGuiTreeNodeFlags_DefaultOpen, "Props (%zu)", props.size()))
        return;
    if (m_propTerrain == &terrain && m_selectedProp >= 0 && m_selectedProp < static_cast<int>(props.size()))
    {
        const Roads::Prop& prop = props[m_selectedProp];
        ImGui::Text("Selected: %s (%s)%s", prop.id.c_str(), Roads::PropModelName(prop.model),
            terrain.PropEdited(m_selectedProp) ? ", edited" : "");
        if (!prop.text.empty())
            ImGui::TextWrapped("Text: %s", prop.text.c_str());
        XMFLOAT3 bounds[2];
        if (terrain.PropBounds(m_selectedProp, bounds))
        {
            using DebugVectorEditor::Edit;
            using DebugVectorEditor::Tools;
            const XMFLOAT3 offset = terrain.GetParams().position;
            XMFLOAT3 position(prop.point.x + offset.x, (bounds[0].y + bounds[1].y) / 2, prop.point.y + offset.z);
            XMFLOAT4 cameraRotation;
            XMStoreFloat4(&cameraRotation, m_player->GetRotation());
            if (Edit("Prop position", &position.x, 3, 0.05f, Tools::Position, nullptr, &cameraRotation, nullptr,
                (prefix + "Prop position").c_str()))
                terrain.SetProp(m_selectedProp, XMFLOAT2(position.x - offset.x, position.z - offset.z), prop.heading);
            float heading = prop.heading;
            if (ImGui::DragFloat("Heading (degrees from north)", &heading, 0.5f, -360, 720, "%.1f"))
                terrain.SetProp(m_selectedProp, prop.point, heading);
            if (ImGui::Button("Remove prop"))
            {
                terrain.RemoveProp(m_selectedProp);
                m_selectedProp = -1;
                m_propTerrain = nullptr;
            }
        }
        else
            ImGui::TextDisabled("Removed.");
    }
    else
        ImGui::TextDisabled("Click a prop to select it.");
    if (terrain.PropEdits())
    {
        if (ImGui::Button("Save prop edits to the roads file"))
        {
            terrain.SaveProps(m_propStatus);
            OutputDebugStringA((m_propStatus + "\n").c_str());
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%zu edited", terrain.PropEdits());
    }
    if (!m_propStatus.empty())
        ImGui::TextWrapped("%s", m_propStatus.c_str());
    ImGui::TreePop();
}

void Game::UpdateObjectSelection()
{
    auto& data = m_renderManager.GetRenderData();
    auto& selection = data.selection;
    // Props are instances of their terrain, so the GPU pick sees only the terrain: a click on one picks the prop the
    // click's ray hits, if any (any other click leaves no prop selected, unless it adds to the selection).
    for (const auto& result : selection.results)
    {
        if (result.request.epoch != selection.epoch)
            continue;
        Terrain* terrain = nullptr;
        for (WorldObject* object : m_pScene->Children())
            if (object == result.object && object->GetObjectType() == ObjectType_Terrain)
                terrain = static_cast<Terrain*>(object);
        if (!terrain)
        {
            if (!result.request.toggle)
            {
                m_propTerrain = nullptr;
                m_selectedProp = -1;
            }
            continue;
        }
        // The click's ray, as the pick's frame saw it (RenderManager sets it when it draws the pick); the prop it hits
        // must be nearer than the ground it meets, which the GPU pick saw when it found the terrain.
        if (!result.request.hasRay)
            continue;
        const XMFLOAT3 origin(result.request.rayOrigin[0], result.request.rayOrigin[1], result.request.rayOrigin[2]);
        const XMFLOAT3 direction(result.request.rayDirection[0], result.request.rayDirection[1], result.request.rayDirection[2]);
        m_selectedProp = terrain->PickProp(origin, direction);
        m_propTerrain = m_selectedProp >= 0 ? terrain : nullptr;
    }
    selection.ConsumeResults();
    const auto* viewport = ImGui::GetMainViewport();
    const auto& io = ImGui::GetIO();
    if (!MouseLookActive() && !io.WantCaptureMouse && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        const float u = (io.MousePos.x - viewport->Pos.x) / viewport->Size.x;
        const float v = (io.MousePos.y - viewport->Pos.y) / viewport->Size.y;
        if (u >= 0 && u < 1 && v >= 0 && v < 1)
            selection.Click(u, v, io.KeyCtrl);
    }
    if (m_settings.m_showDebugUI && !m_selectionUIWasVisible)
        selection.reveal = selection.latest;
    m_selectionUIWasVisible = m_settings.m_showDebugUI;
    data.highlights.clear();
    if (m_propTerrain && !selection.Contains(m_propTerrain))
    {
        m_propTerrain = nullptr;
        m_selectedProp = -1;
    }
    for (auto* object : m_pScene->Children())
    {
        if (!selection.Contains(object)) continue;
        ObjectHighlight highlight;
        const auto* bounds = object->GetBoundingBox();
        highlight.bounds[0] = bounds[0];
        highlight.bounds[1] = bounds[1];
        // A terrain with a prop selected highlights the prop, not the whole terrain.
        if (object == m_propTerrain && !static_cast<Terrain*>(object)->PropBounds(m_selectedProp, highlight.bounds))
            continue;
        highlight.occlusion = m_settings.m_highlightsThroughGeometry
            ? HighlightOcclusion::AlwaysVisible : HighlightOcclusion::SceneDepth;
        data.highlights.push_back(highlight);
    }
}

HRESULT Game::UpdateDebugUI(ImGuiContext* imGuiContext)
{
    UpdateObjectSelection();
    // The window procedure drops key presses while this is set, so it must clear whenever the window isn't drawn:
    // closing the window while it had keyboard focus would otherwise leave every key, Tab included, ignored.
    m_bDebugUIKeyCaptured = false;
    // Mouse look turning on (at start, Esc, or the UI's checkbox) takes the keyboard from the UI too: a focused debug
    // window would otherwise keep capturing it (keyboard navigation), and movement and Esc would never reach the game.
    if (MouseLookActive() && !m_mouseLookWasActive)
        ImGui::SetWindowFocus(nullptr);
    m_mouseLookWasActive = MouseLookActive();
    if (!m_settings.m_showDebugUI)
    {
        return S_OK;
    }

    // Perf overlay
    if (m_settings.m_showPerfGraph)
    {
        ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImVec2 window_size = ImVec2(viewport->Size.x, 250.0f);  // 150 px tall
        ImVec2 window_pos = ImVec2(viewport->Pos.x, viewport->Pos.y + viewport->Size.y - window_size.y - 10.0f);

        ImGui::SetNextWindowPos(window_pos);
        ImGui::SetNextWindowSize(window_size);
        ImGui::SetNextWindowBgAlpha(0.0); // Optional: translucent background


        ImVec4 transparent = ImVec4(0, 0, 0, 0); // RGBA with 0 alpha
        ImPlot::GetStyle().Colors[ImPlotCol_PlotBg] = transparent;
        ImPlot::GetStyle().Colors[ImPlotCol_PlotBorder] = transparent;
        ImPlot::GetStyle().Colors[ImPlotCol_FrameBg] = transparent; // Optional
        ImPlot::GetStyle().Colors[ImPlotCol_LegendBg] = transparent; // Optional

        ImPlot::GetStyle().Colors[ImPlotCol_Line] = ImVec4(0.8f, 0.8f, 0.8f, 1.0f);
        ImPlot::GetStyle().LineWeight = 2.0f;

        if (ImGui::Begin("TransparentPlot", nullptr,
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
            ImGuiWindowFlags_NoBackground))
        {
            // The plot fills the window, so its x axis isn't cut off below it.
            if (ImPlot::BeginPlot("##Performance", ImVec2(-1, -1)))
            {
                ImPlot::SetupAxisLimitsConstraints(ImAxis_Y1, 0.0, 60.0);
                ImPlot::SetupAxes("Seconds", "MS", ImPlotAxisFlags_AutoFit, ImPlotAxisFlags_AutoFit);
                ImPlot::PlotLine("Frame Duration", m_timeStamps, m_frameDurations, FRAME_DURATION_HISTORY_SIZE,
                    ImPlotLineFlags_None, m_timestampIndex);
                ImPlot::EndPlot();
            }
        }
        ImGui::End();   // Every Begin needs an End, even when the window is skipped.
    }


    // Debug Settings 
    bool bOpen = true;
    ImGuiViewport* mainViewport = ImGui::GetMainViewport();
    const float uiScales[] = { 1.0f, 1.25f, 1.5f, 2.0f };
    const float uiScale = uiScales[std::max(0, std::min(3, m_settings.m_debugUIScale))];
    const float defaultWidth = std::min(1100.0f, 600.0f * uiScale);
    auto& placement = m_settings.m_debugUISeparateWindow
        ? m_settings.m_debugUISeparatePlacement : m_settings.m_debugUIOverlayPlacement;
    if (!m_settings.m_debugUISeparateWindow)
        ImGui::SetNextWindowViewport(mainViewport->ID);
    else
    {
        ImGuiWindowClass windowClass;
        windowClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge;
        ImGui::SetNextWindowClass(&windowClass);
    }
    if (m_settings.m_debugUIResetLayout)
    {
        ImGui::SetNextWindowPos(m_settings.m_debugUISeparateWindow
            ? DefaultSeparateUIPosition(*mainViewport, defaultWidth)
            : ImVec2(mainViewport->Pos.x + 25, mainViewport->Pos.y + 50), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(defaultWidth, std::max(250.0f, std::min(800.0f, mainViewport->Size.y - 80.0f))), ImGuiCond_Always);
        m_settings.m_debugUIResetLayout = false;
    }
    else if (placement.valid)
    {
        const ImGuiCond condition = m_settings.m_debugUIApplySavedPlacement ? ImGuiCond_Always : ImGuiCond_Once;
        ImGui::SetNextWindowPos(ImVec2(static_cast<float>(placement.x), static_cast<float>(placement.y)), condition);
        ImGui::SetNextWindowSize(ImVec2(static_cast<float>(placement.width), static_cast<float>(placement.height)), condition);
    }
    m_settings.m_debugUIApplySavedPlacement = false;
    if (!ImGui::Begin("Debug UI", &bOpen, ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings))
    {
        if (!bOpen) m_settings.m_showDebugUI = false;
        ImGui::End();
        return S_FALSE;
    }
    if (!bOpen) m_settings.m_showDebugUI = false;

    const ImVec2 windowPos = ImGui::GetWindowPos(), windowSize = ImGui::GetWindowSize();
    placement.x = static_cast<int>(windowPos.x);
    placement.y = static_cast<int>(windowPos.y);
    placement.width = static_cast<int>(windowSize.x);
    placement.height = static_cast<int>(windowSize.y);
    placement.valid = true;

    ImGuiIO& io = ImGui::GetIO();

    m_bDebugUIKeyCaptured = bOpen && io.WantCaptureKeyboard;

    const char* scaleLabels[] = { "100%", "125%", "150%", "200%" };
    ImGui::SetNextItemWidth(88);
    if (ImGui::Combo("UI Scale", &m_settings.m_debugUIScale, scaleLabels, 4))
        SaveDebugUIPreferences(m_settings);
    ImGui::SameLine();
    const char* modes[] = { "Overlay", "Separate window" };
    int mode = m_settings.m_debugUISeparateWindow ? 1 : 0;
    ImGui::SetNextItemWidth(155);
    if (ImGui::Combo("Display", &mode, modes, 2))
    {
        m_settings.m_debugUISeparateWindow = mode != 0;
        const auto& nextPlacement = m_settings.m_debugUISeparateWindow
            ? m_settings.m_debugUISeparatePlacement : m_settings.m_debugUIOverlayPlacement;
        m_settings.m_debugUIResetLayout = !nextPlacement.valid;
        m_settings.m_debugUIApplySavedPlacement = nextPlacement.valid;
        SaveDebugUIPreferences(m_settings);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Reset UI"))
        ResetDebugUI();
    ImGui::Separator();

    if (ImGui::CollapsingHeader("Stats", ImGuiTreeNodeFlags_DefaultOpen))
    {
        // Basic info
        ImGui::Text("Simulation Time %.3f seconds", m_renderManager.GetRenderData().time);
        ImGui::Text("Average %.3f ms/frame (%.1f FPS)", 1000.0f / io.Framerate, io.Framerate);
        ImGui::Separator();
        ImGui::Text("Skinned: %d \t Sticks: %d \t Leaves: %d", m_renderManager.GetRenderData().frameStats[WORLD_MATRIX_COMPUTED_STAT].stat,
            m_renderManager.GetRenderData().frameStats[NUM_STICKS_STAT].stat,
            m_renderManager.GetRenderData().frameStats[NUM_LEAVES_STAT].stat);
        ImGui::Text("UI %d vertices, %d indices (%d triangles)", io.MetricsRenderVertices, io.MetricsRenderIndices, io.MetricsRenderIndices / 3);
    }

    static bool uiPaused = false;

    if (ImGui::CollapsingHeader("Profile", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::PushTextWrapPos();
        if (ImGui::Checkbox("Enable profiling", &m_profilingEnabled))
            m_lastProfile.valid = false;
        ImGui::TextWrapped("Applies next frame. CPU timers and GPU timestamp queries add profiling overhead; no extra GPU wait is added.");
        if (m_sceneLoadTiming.complete)
            ImGui::Text("Last scene load: %.0f ms (definition %.0f, generation %.0f, graphics %.0f)",
                m_sceneLoadTiming.TotalMs(), m_sceneLoadTiming.definitionMs,
                m_sceneLoadTiming.generationMs, m_sceneLoadTiming.graphicsMs);
        if (!m_profilingEnabled)
        {
            ImGui::TextDisabled("Profiling disabled.");
        }
        else if (!m_lastProfile.valid)
        {
            ImGui::TextDisabled("Waiting for a completed profile frame...");
        }
        else
        {
            const auto& profile = m_lastProfile;
            ImGui::TextDisabled("Last completed frame; inactive GPU passes report zero.");
            char adapter[512];
            if (WideCharToMultiByte(CP_UTF8, 0, profile.adapter.c_str(), -1, adapter, sizeof(adapter), nullptr, nullptr))
                ImGui::Text("Adapter: %s", adapter);
            else
                ImGui::Text("Adapter name unavailable (Win32 error %lu)", GetLastError());

            ImGui::SeparatorText("CPU timings");
            ImGui::Text("Scene update (includes worker wait): %.3f ms", profile.sceneUpdateMs);
            ImGui::Text("DXR draw upload: %.3f ms", profile.drawUploadMs);
            ImGui::Text("BLAS input snapshot: %.3f ms (%s)", profile.blasSnapshotMs,
                profile.reusedBLAS ? "reused" : "updated");
            ImGui::Text("BLAS hash / descriptors: %.3f / %.3f ms", profile.blasHashMs, profile.blasDescriptorsMs);
            ImGui::Text("BLAS / TLAS build calls: %.3f / %.3f ms", profile.blasSubmitMs, profile.tlasSubmitMs);

            ImGui::SeparatorText("GPU timings");
            static const char* passNames[] = { "Frame", "Shadow", "Main", "Deformation", "BLAS", "TLAS", "Rays", "Anti-aliasing" };
            static_assert(_countof(passNames) == static_cast<size_t>(ProfilePass::Count));
            for (size_t pass = 0; pass < _countof(passNames); ++pass)
                ImGui::Text("%s: %.3f ms", passNames[pass], profile.gpuMs[pass]);
            ImGui::TextDisabled("Pass times are not exhaustive or additive to frame time.");

            ImGui::SeparatorText("Work");
            ImGui::Text("Pose branches rebuilt / reused: %u / %u", profile.rebuiltPoseBranches, profile.reusedPoseBranches);
            ImGui::Text("Objects drawn / culled: %u / %u", profile.drawnObjects, profile.culledObjects);
            ImGui::Text("DXR draw records: %u", profile.drawRecords);
            ImGui::Text("DXR world / skinned vertices: %u / %u", profile.worldVertices, profile.skinnedVertices);
            ImGui::Text("Source index entries: %u; dispatch groups: %u", profile.indexEntries, profile.dispatchGroups);
            ImGui::Text("Dynamic BLASes rebuilt / refit / reused: %u / %u / %u", profile.dynamicBlasBuilds,
                profile.dynamicBlasRefits, profile.dynamicBlasReuses);
            ImGui::Text("TLAS instances: %u", profile.tlasInstances);
            ImGui::Text("Static BLAS: %s, %.1f MB", profile.builtStaticBLAS ? "Built" : profile.compactedStaticBLAS ? "Compacted" : "Reused",
                profile.staticBlasBytes / (1024.0 * 1024.0));

            ImGui::SeparatorText("Memory");
            constexpr double bytesPerKiB = 1024.0;
            constexpr double bytesPerMiB = 1024.0 * 1024.0;
            ImGui::Text("CPU pose cache: %.2f KiB", profile.poseCacheBytes / bytesPerKiB);
            ImGui::Text("Draw upload live / reserved: %.2f / %.2f KiB",
                profile.drawUploadBytes / bytesPerKiB, profile.drawUploadCapacityBytes / bytesPerKiB);
            ImGui::Text("World vertex capacity: %.2f MiB", profile.worldVertexCapacityBytes / bytesPerMiB);
            ImGui::Text("Acceleration structures + scratch: %.2f MiB", profile.accelerationStructureBytes / bytesPerMiB);
        }
        ImGui::PopTextWrapPos();
    }

    if (ImGui::CollapsingHeader("Controls", ImGuiTreeNodeFlags_DefaultOpen))
    {
        //Pause
        ImGui::Checkbox("Pause", &m_settings.m_paused);
        // Esc turns mouse look back on from the keyboard; the UI can't, as the mouse is the UI's while it's off.
        ImGui::Checkbox("Mouse look (Esc)", &m_mouseLook);
        float boost = m_player->GetFlyBoost();
        if (ImGui::SliderFloat("Fly boost (Shift, wheel)", &boost, CameraMotion::MinBoost, CameraMotion::MaxBoost, "%.0fx"))
            m_player->SetFlyBoost(boost);

        // Scene time: camera paths, tides and the rest. Growth time: how far plants have grown (key 0 restarts it,
        // Shift+0 restarts both, G pauses growth).
        double rangeMin = 0.0, rangeMax = m_timeLargest;
        if (ImGui::SliderScalar("Scene time", ImGuiDataType_Double, &m_timeCurrent, &rangeMin, &rangeMax, "%.3f", 0 /*flags*/)
            && m_settings.m_paused)
            ApplySceneCamera(m_sceneDefinition, *m_player, m_timeCurrent);
        double growthMax = __max(m_growthLargest, 1.0);
        ImGui::SliderScalar("Growth time", ImGuiDataType_Double, &m_growthTime, &rangeMin, &growthMax, "%.3f", 0);
        ImGui::Checkbox("Pause growth (G)", &m_growthPaused);
        ImGui::SameLine();
        if (ImGui::Button("Restart growth (0)"))
            m_restartGrowth = true;
        float growthSpeed = static_cast<float>(m_growthSpeed);
        if (ImGui::SliderFloat("Growth speed", &growthSpeed, 0.1f, 10.0f, "%.2fx", ImGuiSliderFlags_Logarithmic))
            m_growthSpeed = growthSpeed;

        // Camera
        using DebugVectorEditor::Edit;
        using DebugVectorEditor::Tools;
        XMFLOAT4 cameraRotation;
        XMStoreFloat4(&cameraRotation, m_player->GetRotation());
        if (Edit("Camera Position", m_player->GetEyePositionPtr(), 3, 0.1f, Tools::Camera, &cameraRotation))
        {
            m_player->SetRotation(XMLoadFloat4(&cameraRotation));
        }
        XMFLOAT3 cameraAngles(0, 0, 0);
        if (Edit("Camera Orientation (degrees)", &cameraAngles.x, 3, 0.25f, Tools::Rotation, &cameraRotation))
        {
            m_player->SetRotation(XMLoadFloat4(&cameraRotation));
        }

        auto& renderData = m_renderManager.GetRenderData();
        auto& lightDirection = renderData.dirLights[0].Direction;
        XMVECTOR sceneCenter = XMLoadFloat3(&renderData.mSceneBounds.Center);
        XMFLOAT3 lightPosition = renderData.shadowLightPosition;
        if (!renderData.shadowLightPositionOverride)
            XMStoreFloat3(&lightPosition, -2.0f * renderData.mSceneBounds.Radius * XMLoadFloat3(&lightDirection));
        if (Edit("Light Position", &lightPosition.x, 3, 0.1f, Tools::LightPosition,
            nullptr, &cameraRotation, &renderData.mSceneBounds.Center))
        {
            XMVECTOR towardCenter = sceneCenter - XMLoadFloat3(&lightPosition);
            if (XMVectorGetX(XMVector3LengthSq(towardCenter)) > 1e-6f)
            {
                renderData.shadowLightPosition = lightPosition;
                renderData.shadowLightPositionOverride = true;
                XMStoreFloat3(&lightDirection, XMVector3Normalize(towardCenter));
            }
        }
        XMFLOAT3 oldLightDirection = lightDirection;
        if (Edit("Light Direction", &lightDirection.x, 3, 0.01f, Tools::Direction))
        {
            XMVECTOR editedDirection = XMLoadFloat3(&lightDirection);
            if (XMVectorGetX(XMVector3LengthSq(editedDirection)) > 1e-6f)
            {
                editedDirection = XMVector3Normalize(editedDirection);
                XMStoreFloat3(&lightDirection, editedDirection);
                if (renderData.shadowLightPositionOverride)
                {
                    float distance = XMVectorGetX(XMVector3Length(sceneCenter - XMLoadFloat3(&renderData.shadowLightPosition)));
                    XMStoreFloat3(&renderData.shadowLightPosition, sceneCenter - distance * editedDirection);
                }
            }
            else
                lightDirection = oldLightDirection;
        }

    }

    if (ImGui::CollapsingHeader("Settings", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::SeparatorText("Common");
#if defined(TREENGINE_WIN32)
        {
            // Window client sizes of common game resolutions. The window resizes at the start of the next frame.
            static const struct { UINT width, height; const char* label; } resolutions[] = {
                { 1280, 720, "1280 x 720 (720p)" }, { 1600, 900, "1600 x 900" }, { 1920, 1080, "1920 x 1080 (1080p)" },
                { 2560, 1440, "2560 x 1440 (1440p)" }, { 3840, 2160, "3840 x 2160 (4K)" } };
            const auto& projection = m_renderManager.GetRenderData().projectionData;
            char current[32];
            snprintf(current, sizeof(current), "%d x %d", projection.screenWidth, projection.screenHeight);
            // The work area of the window's monitor, in client pixels, to mark sizes that won't fit on it.
            MONITORINFO monitor = { sizeof(monitor) };
            const bool haveMonitor = m_hwnd && GetMonitorInfoW(MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
            if (ImGui::BeginCombo("Window size", current))
            {
                for (const auto& resolution : resolutions)
                {
                    const bool selected = projection.screenWidth == static_cast<int>(resolution.width)
                        && projection.screenHeight == static_cast<int>(resolution.height);
                    const bool fits = !haveMonitor
                        || (resolution.width <= static_cast<UINT>(monitor.rcWork.right - monitor.rcWork.left)
                            && resolution.height <= static_cast<UINT>(monitor.rcWork.bottom - monitor.rcWork.top));
                    char label[64];
                    snprintf(label, sizeof(label), "%s%s", resolution.label, fits ? "" : "  (larger than this monitor)");
                    if (ImGui::Selectable(label, selected))
                    {
                        m_pendingWindowWidth = resolution.width;
                        m_pendingWindowHeight = resolution.height;
                    }
                    if (selected)
                        ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
        }
#endif
        ImGui::Checkbox("Enable shadows", &m_settings.m_shadowsEnabled);
        ImGui::SliderInt("Shadow cascades", &m_settings.m_shadowCascades, 1, RenderData::MaxShadowCascades);
        ImGui::SliderInt("Far cascade interval", &m_settings.m_shadowFarCascadeInterval, 1, 4);
        ImGui::SliderFloat("Shadow distance", &m_settings.m_shadowDistance, 10.0f, 1000.0f, "%.0f m", ImGuiSliderFlags_Logarithmic);
        ImGui::SliderFloat("Smallest shadow caster (texels)", &m_settings.m_shadowMinCasterTexels, 0.0f, 128.0f, "%.0f");
        ImGui::SliderInt("Far shadow LOD level", &m_settings.m_shadowLayoutLevel, 0, 8);
        auto& sceneRenderSettings = m_renderManager.GetRenderData();
        ImGui::Checkbox("Enable Post Processing", &sceneRenderSettings.enablePostProcessing);
        int antialiasing = static_cast<int>(m_settings.m_antialiasing);
        if (ImGui::Combo("Anti-aliasing", &antialiasing, "None\0SMAA 1x\0TAA\0FSR\0DLSS\0"))
            m_settings.m_antialiasing = static_cast<Settings::Antialiasing>(antialiasing);
        if (m_settings.m_antialiasing == Settings::Antialiasing::Smaa)
            ImGui::Checkbox("Show SMAA edges", &m_settings.m_showAntialiasingEdges);
        const bool temporal = m_settings.m_antialiasing == Settings::Antialiasing::Taa
            || m_settings.m_antialiasing == Settings::Antialiasing::Fsr || m_settings.m_antialiasing == Settings::Antialiasing::Dlss;
        const char* upscalerStatus = m_renderManager.GetRenderData().upscalerStatus;
        if (temporal && strncmp(upscalerStatus, "unavailable", 11) == 0)
        {
            // The backend failed to load (for FSR and DLSS, usually their DLLs missing next to the executable, or
            // for DLSS a GPU or driver without it).
            const char* modeNames[] = { "None", "SMAA", "TAA", "FSR", "DLSS" };
            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "  %s %s", modeNames[static_cast<int>(m_settings.m_antialiasing)],
                upscalerStatus);
            ImGui::TextDisabled("  Rendering without anti-aliasing; TAA is the built-in alternative.");
        }
        else if (temporal)
        {
            if (upscalerStatus[0])
                ImGui::TextDisabled("  %s", upscalerStatus);
            // Render scale: the scene renders at a fraction of the window and the backend upscales (Game/Upscaler.h).
            using UpscalerMath::Preset;
            static bool customScale = false;
            int preset = static_cast<int>(customScale ? Preset::Custom : UpscalerMath::PresetForScale(m_settings.m_renderScale));
            if (ImGui::Combo("Render scale", &preset,
                "Native\0Quality (67%)\0Balanced (59%)\0Performance (50%)\0Ultra performance (33%)\0Custom\0"))
            {
                customScale = preset == static_cast<int>(Preset::Custom);
                if (!customScale)
                    m_settings.m_renderScale = UpscalerMath::PresetScale(static_cast<Preset>(preset), m_settings.m_renderScale);
            }
            if (preset == static_cast<int>(Preset::Custom))
                ImGui::SliderFloat("Scale", &m_settings.m_renderScale, 0.33f, 1.0f, "%.2f");
            const auto& renderData = m_renderManager.GetRenderData();
            ImGui::Text("  Render %u x %u -> %d x %d", renderData.renderWidth, renderData.renderHeight,
                renderData.projectionData.screenWidth, renderData.projectionData.screenHeight);
            if (m_settings.m_renderScale < 1 && m_settings.m_motionView != Settings::MotionView::Off)
                ImGui::TextDisabled("  Native while a motion vector view is shown");
            if (m_settings.m_antialiasing == Settings::Antialiasing::Fsr)
                ImGui::SliderFloat("Sharpness", &m_settings.m_upscalerSharpness, 0.0f, 1.0f, "%.2f");
        }
        ImGui::Checkbox("Hashed alpha test", &m_settings.m_hashedAlphaTest);
        ImGui::Checkbox("View culling", &m_settings.m_viewCulling);
        ImGui::Checkbox("Batch instances", &m_settings.m_batchInstances);
        ImGui::SliderInt("LOD fade frames", &m_settings.m_lodFadeFrames, 0, 120);
        ImGui::Checkbox("Stream terrain", &m_settings.m_terrainStreaming);
        ImGui::SliderFloat("LOD distance scale", &m_settings.m_lodDistanceScale, 0.25f, 4.0f, "%.2f");
        ImGui::Checkbox("HDR", &m_settings.m_hdr);
        if (m_settings.m_hdr)
        {
            int tonemap = static_cast<int>(m_settings.m_tonemap);
            if (ImGui::Combo("Tonemap", &tonemap, "Clamp\0ACES\0AgX\0"))
                m_settings.m_tonemap = static_cast<Settings::Tonemap>(tonemap);
            ImGui::SliderFloat("Exposure (EV)", &m_settings.m_exposure, -4.0f, 4.0f, "%.1f");
        }
        int motionView = static_cast<int>(m_settings.m_motionView);
        if (ImGui::Combo("Motion vectors", &motionView, "Off\0Motion\0Reprojected history\0History\0"))
            m_settings.m_motionView = static_cast<Settings::MotionView>(motionView);
        ImGui::SliderFloat("Blur Amount", &sceneRenderSettings.blurAmount, 0.0f, 2.5f, "%.2f");
        ImGui::SliderFloat("Water motion speed", &m_settings.m_waterMotionSpeed, 0.0f, 4.0f, "%.2fx");
        ImGui::Checkbox("Show Performance Graphs", &m_settings.m_showPerfGraph);

        ImGui::SeparatorText("DXR");
        ImGui::Checkbox("Enable DXR", &m_settings.m_dxrEnabled);
        if (!m_settings.m_dxrEnabled) ImGui::TextDisabled("Enable DXR to use these options.");

        ImGui::BeginDisabled(!m_settings.m_dxrEnabled);
        const auto& micromaps = sceneRenderSettings.opacityMicromaps;
        if (micromaps.supported)
        {
            ImGui::Checkbox("Opacity micromaps", &m_settings.m_opacityMicromaps);
            const double states = static_cast<double>(micromaps.states[0] + micromaps.states[1] + micromaps.states[2] + micromaps.states[3]);
            if (states > 0)
            {
                ImGui::Text("  %u micromaps + %u uniform triangles, level %u, %.1f KB", micromaps.micromaps,
                    micromaps.specialTriangles, micromaps.subdivisionLevel, micromaps.bytes / 1024.0);
                ImGui::Text("  Micro-triangles: %.0f%% opaque, %.0f%% transparent, %.0f%% any-hit",
                    100.0 * micromaps.states[1] / states, 100.0 * micromaps.states[0] / states,
                    100.0 * (micromaps.states[2] + micromaps.states[3]) / states);
            }
        }
        else
            ImGui::TextDisabled("Opacity micromaps: needs DXR tier 1.2");
        ImGui::Checkbox("Trace transmissive reflections", &m_settings.m_waterReflections);
        if (m_settings.m_waterReflections)
            ImGui::SliderInt("Reflection rays", &m_settings.m_waterReflectionRays, 1, 32);
        if (ImGui::TreeNode("Ray costs"))
        {
            ImGui::Checkbox("Contact shading rays", &m_settings.m_rayContactShading);
            ImGui::SliderInt("Sun shadow samples (0: scene)", &m_settings.m_sunShadowSamplesOverride, 0, 32);
            ImGui::Checkbox("Any-hit alpha test", &m_settings.m_rayAlphaTest);
            ImGui::Checkbox("Opaque geometry skips any-hit", &m_settings.m_rayOpaqueGeometry);
            ImGui::SliderInt("Contact probes", &m_settings.m_contactProbes, 1, 32);
            ImGui::Checkbox("Rotate contact probes (TAA)", &m_settings.m_contactRotate);
            ImGui::SliderInt("Water reflection rays", &m_settings.m_waterReflectionRays, 1, 32);
            ImGui::Checkbox("Rotate reflection rays (TAA)", &m_settings.m_reflectionRotate);
            ImGui::Checkbox("Reflection rays scale with roughness", &m_settings.m_reflectionAdaptive);
            ImGui::Checkbox("Contact probes ignore alpha", &m_settings.m_contactOpaqueProbes);
            ImGui::SliderFloat("Contact full-count distance (0: all)", &m_settings.m_contactFullDistance, 0.0f, 100.0f, "%.0f m");
            ImGui::TreePop();
        }
        ImGui::EndDisabled();

        ImGui::SeparatorText("Raster");
        if (m_settings.m_dxrEnabled) ImGui::TextDisabled("Disable DXR to use these options.");
        ImGui::BeginDisabled(m_settings.m_dxrEnabled);
        ImGui::Checkbox("Show Shadow Map buffer", &m_settings.m_showShadowBuffer);
        ImGui::Checkbox("Use Wireframe", &m_settings.m_wireframe);
        ImGui::Checkbox("Hashed alpha test", &m_settings.m_hashedAlphaTest);
        ImGui::EndDisabled();
    }

    int nextInputBuffer = 0;

    auto& objectSelection = m_renderManager.GetRenderData().selection;
    if (objectSelection.reveal) ImGui::SetNextItemOpen(true);
    if (ImGui::CollapsingHeader("Scene", ImGuiTreeNodeFlags_DefaultOpen))
    {
        // Scene select
        if (ImGui::ArrowButton("##previousScene", ImGuiDir_Left))
        {
            m_advanceScene = true;
            m_advanceSceneAmount = -1;
        }
        ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
        if (ImGui::ArrowButton("##nextScene", ImGuiDir_Right))
        {
            m_advanceScene = true;
            m_advanceSceneAmount = 1;
        }
        ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
        ImGui::Text("Scene %d - %s", m_currentScene, m_sceneDefinition.name.c_str());

        ImGui::TextWrapped("%s", DebugRelativePath(m_sceneFilename).c_str());
        const int selected = m_sceneSelection.empty() ? -1 : m_loader.Catalog().FindPath(m_sceneSelection);
        const auto selectionLabel = selected >= 0 ? m_loader.Catalog().Entries()[selected].Label() : m_sceneSelection;
        if (ImGui::BeginCombo("Available scenes", selectionLabel.c_str()))
        {
            for (const auto& entry : m_loader.Catalog().Entries())
                if (ImGui::Selectable(entry.Label().c_str(), entry.filename == m_sceneSelection))
                {
                    m_sceneSelection = entry.filename;
                    if (m_sceneSelection != m_sceneFilename)
                        m_sceneLoadRequest = m_sceneSelection;
                }
            ImGui::EndCombo();
        }
        if (ImGui::Button("Reload")) m_sceneLoadRequest = m_sceneFilename;
        ImGui::SameLine();
        if (ImGui::Button("Refresh")) m_sceneRefreshRequested = true;
#if defined(TREENGINE_WIN32)
        ImGui::BeginDisabled(!m_sceneIsUser);
        if (ImGui::Button("Save"))
        {
            m_sceneSaveAs = false;
            m_pendingSavePath = m_sceneFilename;
            m_sceneConfirmSave = true;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Save As"))
        {
            snprintf(m_saveSceneName, sizeof(m_saveSceneName), "%s", m_sceneDefinition.name.c_str());
            m_saveSceneStem[0] = 0;
            ImGui::OpenPopup("Save scene as");
        }
        if (ImGui::BeginPopupModal("Save scene as", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::InputText("Display name", m_saveSceneName, sizeof(m_saveSceneName));
            ImGui::InputText("Filename (without .scene.json)", m_saveSceneStem, sizeof(m_saveSceneStem));
            ImGui::TextWrapped("Directory: %s", DebugRelativePath(m_loader.Catalog().UserDirectory()).c_str());
            if (ImGui::Button("Save file"))
            {
                try
                {
                    if (!m_saveSceneName[0]) throw std::runtime_error("A display name is required");
                    m_pendingSavePath = m_loader.Catalog().UserFilename(m_saveSceneStem);
                    m_pendingSaveName = m_saveSceneName;
                    m_pendingSaveStem = m_saveSceneStem;
                    m_sceneSaveAs = true;
                    m_sceneSaveOverwrite = false;
                    if (GetFileAttributesW(SceneData::WidePath(m_pendingSavePath).c_str()) != INVALID_FILE_ATTRIBUTES)
                        m_sceneConfirmSave = true;
                    else m_sceneSaveRequested = true;
                    ImGui::CloseCurrentPopup();
                }
                catch (const std::runtime_error& error)
                {
                    m_sceneError = error.what();
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
            if (!m_sceneError.empty()) ImGui::TextWrapped("%s", m_sceneError.c_str());
            ImGui::EndPopup();
        }
        if (m_sceneConfirmSave)
        {
            ImGui::OpenPopup("Overwrite scene?");
            m_sceneConfirmSave = false;
        }
        if (ImGui::BeginPopupModal("Overwrite scene?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::TextWrapped("Replace %s?", DebugRelativePath(m_pendingSavePath).c_str());
            if (ImGui::Button("Overwrite"))
            {
                m_sceneSaveOverwrite = true;
                m_sceneSaveRequested = true;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
#endif
        if (!m_sceneError.empty()) ImGui::TextWrapped("Scene operation failed: %s", m_sceneError.c_str());
        else if (!m_sceneStatus.empty()) ImGui::TextWrapped("%s", m_sceneStatus.c_str());
        for (const auto& diagnostic : m_loader.Catalog().Diagnostics())
            ImGui::TextWrapped("Discovery: %s", diagnostic.c_str());
        ImGui::Checkbox("Show highlights through geometry", &m_settings.m_highlightsThroughGeometry);
        ImGui::Checkbox("Show road centerlines", &m_settings.m_showRoads);
        if (objectSelection.reveal) ImGui::SetNextItemOpen(true);
        if (ImGui::TreeNodeEx("Objects", ImGuiTreeNodeFlags_DefaultOpen,
            "Objects (%zu)", m_pScene->Children().size()))
        {
            for (WorldObject* obj : m_pScene->Children())
            {
                WorldObjectParams& params = obj->GetParams();
                ImGui::PushID(obj);
                const char* objectName = params.name.empty()
                    ? s_szObjectTypeNames[obj->GetObjectType()] : params.name.c_str();
                const bool objectOpen = ImGui::TreeNodeEx("Object", ImGuiTreeNodeFlags_OpenOnArrow
                    | (objectSelection.Contains(obj) ? ImGuiTreeNodeFlags_Selected : 0), "%s", objectName);
                if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
                    objectSelection.SelectRow(obj, ImGui::GetIO().KeyCtrl);
                DebugObjectSelection::RevealRow(obj, objectSelection);
                if (objectOpen)
                {
                    ImGui::Text("Object type: %s", s_szObjectTypeNames[obj->GetObjectType()]);
                    ImGui::Text("Generator: %s", GeneratorTypeName(params.generatorType));
                    if (params.generatorType == PrimitiveGeneratorType)
                        ImGui::Text("Primitive: %s", s_szPrimitiveTypeNames[params.primitiveType]);
                    ImGui::Text("Instances: %u (maximum %u)", obj->GetNumInstances(), obj->GetMaxInstances());
                    using DebugVectorEditor::Edit;
                    using DebugVectorEditor::Tools;
                    XMFLOAT3 position, scale, angles(0, 0, 0);
                    XMFLOAT4 rotation, cameraRotation;
                    XMStoreFloat3(&position, obj->GetPosition());
                    XMStoreFloat3(&scale, obj->GetScale());
                    XMStoreFloat4(&rotation, obj->GetRotation());
                    XMStoreFloat4(&cameraRotation, m_player->GetRotation());
                    const std::string prefix = std::string(objectName) + " / ";
                    if (Edit("Position", &position.x, 3, 0.1f, Tools::Position, nullptr, &cameraRotation,
                        nullptr, (prefix + "Position").c_str()))
                    {
                        obj->SetPosition(XMLoadFloat3(&position));
                        params.position = position;
                    }
                    if (Edit("Rotation (degrees)", &angles.x, 3, 0.25f, Tools::Rotation, &rotation,
                        nullptr, nullptr, (prefix + "Rotation (degrees)").c_str()))
                    {
                        obj->SetRotation(XMLoadFloat4(&rotation));
                        params.rotation = rotation;
                    }
                    if (Edit("Scale", &scale.x, 3, 0.01f, Tools::Scale, nullptr, nullptr, nullptr, (prefix + "Scale").c_str()))
                    {
                        if (std::abs(scale.x) > 1e-6f && std::abs(scale.y) > 1e-6f && std::abs(scale.z) > 1e-6f)
                        {
                            obj->SetScale(XMLoadFloat3(&scale));
                            params.scale = scale;
                        }
                    }
                    const auto authoredObject = std::find_if(m_sceneDefinition.objects.begin(), m_sceneDefinition.objects.end(),
                        [&params](const auto& entry) { return entry->id == params.name; });
                    if (authoredObject != m_sceneDefinition.objects.end() && !(*authoredObject)->instanceOf.empty())
                    {
                        ImGui::TextDisabled("Editing UV scale makes this instance independent.");
                    }
                    if (Edit("UV Scale", &params.textureCoordScale.x, 2, 0.01f, Tools::Scale,
                        nullptr, nullptr, nullptr, (prefix + "UV Scale").c_str()))
                    {
                        m_debugUvEdits[params.name] = params.textureCoordScale;
                    }
                    ImGui::Text("Animation speed: %.3f; depth LOD: %d", params._animationSpeed, params.depthLOD);
                    std::string lodDistances;
                    for (const float distance : params.lod.ScreenSpace() ? params.lod.screenHeights : params.lod.distances)
                    {
                        char text[32];
                        snprintf(text, sizeof(text), "%s%.2f", lodDistances.empty() ? "" : ", ", distance);
                        lodDistances += text;
                    }
                    ImGui::Text(params.lod.ScreenSpace() ? "LOD screen heights (px): %s; hysteresis %.2f"
                        : "LOD distances: %s; hysteresis %.2f", lodDistances.c_str(), params.lod.hysteresis);
                    ImGui::Text("Cube map: %s", params.cubeMap ? "yes" : "no");
                    const auto* bounds = obj->GetBoundingBox();
                    DebugVectorEditor::ReadOnly((prefix + "Bounds minimum").c_str(), &bounds[0].x, 3);
                    DebugVectorEditor::ReadOnly((prefix + "Bounds maximum").c_str(), &bounds[1].x, 3);
                    if (obj->GetObjectType() == ObjectType_Terrain)
                    {
                        // Anti-tiling of the ground and road surfaces (Shaders/AntiTiling.hlsli), live; Save keeps it.
                        auto& terrain = *static_cast<Terrain*>(obj);
                        bool antiTiling = terrain.AntiTiling();
                        float variation = terrain.Variation(), variationSize = terrain.VariationSize();
                        bool changed = ImGui::Checkbox("Anti-tiling", &antiTiling);
                        ImGui::BeginDisabled(!antiTiling);
                        changed |= ImGui::SliderFloat("Color drift", &variation, 0, 1, "%.2f");
                        changed |= ImGui::SliderFloat("Drift size (m)", &variationSize, 1, 500, "%.0f",
                            ImGuiSliderFlags_Logarithmic);
                        ImGui::EndDisabled();
                        if (changed && FAILED(terrain.SetAntiTiling(m_renderManager, antiTiling, variation, variationSize)))
                            m_sceneError = "The terrain's anti-tiling could not be updated";
                        // Wear across the road surfaces (Shaders/RoadWear.hlsli), live.
                        float roadWear = terrain.RoadWear();
                        if (ImGui::SliderFloat("Road wear", &roadWear, 0, 1, "%.2f"))
                            terrain.SetRoadWear(roadWear);
                        // Ragged road edges, live in raster (DXR takes a change from or to 0 at the next scene load).
                        float roadEdges = terrain.RoadEdges();
                        if (ImGui::SliderFloat("Road edges", &roadEdges, 0, 0.4f, "%.2f"))
                            terrain.SetRoadEdges(roadEdges);
                        // Potholes, patches, cracks, oil stains and puddles (Shaders/RoadWear.hlsli), live.
                        float roadDecals = terrain.RoadDecals();
                        if (ImGui::SliderFloat("Road decals", &roadDecals, 0, 1, "%.2f"))
                            terrain.SetRoadDecals(roadDecals);
                        // Needle litter over the road surfaces, live in a scene that loads with some.
                        float roadLitter = terrain.RoadLitter();
                        if (ImGui::SliderFloat("Road litter", &roadLitter, 0, 1, "%.2f")
                            && FAILED(terrain.SetRoadLitter(m_renderManager, roadLitter)))
                            m_sceneError = "The terrain's road litter could not be updated";
                        ShowPropEditor(terrain, prefix);
                    }
                    if (params.generatorType == ModelGeneratorType)
                    {
                        const auto& model = static_cast<const GltfModelParams&>(params);
                        ImGui::Text("Force lit: %s", model.forceLit ? "yes" : "no");
                        if (model.asset)
                        {
                            ShowGltfInspector(*model.asset, m_renderManager);
                        }
                    }

                    if (ImGui::TreeNode("Render materials"))
                    {
                        std::set<const Material*> shown;
                        for (const RenderUnit* unit : m_renderManager.GetRenderUnits())
                        {
                            if (std::find(unit->reservations.begin(), unit->reservations.end(), obj) == unit->reservations.end())
                                continue;
                            const Material* material = unit->m_material;
                            if (!material || !shown.insert(material).second) continue;
                            const std::string name = DebugRelativePath(material->m_name);
                            if (ImGui::TreeNodeEx(material, ImGuiTreeNodeFlags_None, "%s",
                                name.empty() ? "Unnamed material" : name.c_str()))
                            {
                                if (ImGui::BeginTable("Binding", 2, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg))
                                {
                                    ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 180);
                                    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
                                    ShowProperty("Skybox", material->m_isSkybox ? "Yes" : "No");
                                    ShowProperty("Base texture bound", material->m_texture ? "Yes" : "No");
                                    ImGui::EndTable();
                                }
                                ShowShaderMaterialDetails(material->m_shaderMaterial);
                                ImGui::TreePop();
                            }
                        }
                        if (shown.empty()) ImGui::TextUnformatted("No renderer-bound materials");
                        ImGui::TreePop();
                    }

                    if (params.generatorType == LSystemGeneratorType)
                    {
                        if (ImGui::TreeNodeEx("L System", ImGuiTreeNodeFlags_DefaultOpen))
                        {
                            WorldObjectParameters<LSystemParams>& lsystemParams = obj->GetParams<LSystemParams>();
                            const auto& generator = lsystemParams.GetGeneratorParameters();
                            const int remainingBuffers = static_cast<int>(_countof(m_settings.m_ruleTextEditBuffers)) - nextInputBuffer;
                            bool canEdit = remainingBuffers > 0
                                && generator._rules.size() <= static_cast<size_t>((remainingBuffers - 1) / 2)
                                && generator._axiom.size() < m_settings.ruleTextBufferSize;
                            for (const auto& rule : generator._rules)
                                canEdit = canEdit && rule.input.size() < m_settings.ruleTextBufferSize
                                    && rule.output.size() < m_settings.ruleTextBufferSize;
                            if (!canEdit)
                            {
                                ImGui::TextWrapped("These rules exceed the live editor's capacity. Edit the scene JSON to change them.");
                                ImGui::TreePop();
                                ImGui::TreePop();
                                ImGui::PopID();
                                continue;
                            }

                            // Iterations - TODO: make this is common code
                            ImGui::PushItemFlag(ImGuiItemFlags_ButtonRepeat, true);
                            if (ImGui::ArrowButton("left", ImGuiDir_Left) &&
                                lsystemParams.GetGeneratorParameters()._numIterations > 0)
                            {
                                lsystemParams.GetGeneratorParameters()._numIterations--;
                                m_resetTree = true;
                            }
                            ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
                            if (ImGui::ArrowButton("right", ImGuiDir_Right))
                            {
                                lsystemParams.GetGeneratorParameters()._numIterations++;
                                m_resetTree = true;
                            }
                            ImGui::PopItemFlag();
                            ImGui::SetNextItemWidth(24);
                            ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
                            ImGui::LabelText("Iterations", "%d", lsystemParams.GetGeneratorParameters()._numIterations);

                            // Axiom and rules
                            strcpy(m_settings.m_ruleTextEditBuffers[nextInputBuffer], lsystemParams.GetGeneratorParameters()._axiom.c_str());
                            ImGui::InputText("Axiom", m_settings.m_ruleTextEditBuffers[nextInputBuffer++], m_settings.ruleTextBufferSize,
                                ImGuiInputTextFlags_CallbackEdit, RuleTextEditCallback, &lsystemParams.GetGeneratorParameters()._axiom);

                            for (int r = 0; r < lsystemParams.GetGeneratorParameters()._rules.size(); r++)
                            {
                                Rule& rule = lsystemParams.GetGeneratorParameters()._rules[r];
                                ImGui::PushID(r);

                                if (ImGui::TreeNodeEx("Rule", ImGuiTreeNodeFlags_DefaultOpen))
                                {
                                    // Rule input
                                    if (!m_settings.isInUse(nextInputBuffer))
                                    {
                                        strcpy(m_settings.m_ruleTextEditBuffers[nextInputBuffer], rule.input.c_str());
                                    }

                                    ImGui::InputText("Input", m_settings.m_ruleTextEditBuffers[nextInputBuffer++], m_settings.ruleTextBufferSize,
                                        ImGuiInputTextFlags_CallbackEdit, RuleTextEditCallback, &rule.input);

                                    // Rule output
                                    if (!m_settings.isInUse(nextInputBuffer))
                                    {
                                        strcpy(m_settings.m_ruleTextEditBuffers[nextInputBuffer], rule.output.c_str());
                                    }

                                    ImGui::InputText("Output", m_settings.m_ruleTextEditBuffers[nextInputBuffer++], m_settings.ruleTextBufferSize,
                                        ImGuiInputTextFlags_CallbackEdit, RuleTextEditCallback, &rule.output);

                                    //ImGui::InputTextMultiline("Output", m_settings.m_ruleTextEditBuffers[nextInputBuffer++], m_settings.ruleTextBufferSize,
                                    //    ImVec2(0, 60), ImGuiInputTextFlags_CallbackEdit, RuleTextEditCallback, &rule.output);

                                    //ImGui::InputInt("Iterations", &rule.numIterations); TODO: Fix this!

                                    ImGui::TreePop();
                                }
                                ImGui::PopID();
                            }
                            ImGui::TreePop();
                        }
                    }
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
            ImGui::TreePop();
        }

        m_settings.m_buffersInUse = nextInputBuffer;
    }

    ImGui::End();



    return S_OK;
}


// Resizes the window so its client area is the size chosen in the debug UI. Runs between frames: the resize
// rebuilds the swap chain through WM_SIZE, as dragging the window's edge does.
void Game::ApplyPendingWindowSize()
{
#if defined(TREENGINE_WIN32)
    if (!m_pendingWindowWidth || !m_pendingWindowHeight || !m_hwnd)
        return;
    const UINT width = m_pendingWindowWidth, height = m_pendingWindowHeight;
    m_pendingWindowWidth = m_pendingWindowHeight = 0;
    if (IsZoomed(m_hwnd))
        ShowWindow(m_hwnd, SW_RESTORE);
    // The app is per-monitor DPI aware, so the frame is measured at the window's own DPI.
    RECT frame = { 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(m_hwnd, GWL_STYLE));
    const DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE));
    if (AdjustWindowRectExForDpi(&frame, style, GetMenu(m_hwnd) != nullptr, exStyle, GetDpiForWindow(m_hwnd)))
        SetWindowPos(m_hwnd, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
            SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
#endif
}

//--------------------------------------------------------------------------------------
// Once per frame processing
//--------------------------------------------------------------------------------------
void Game::ComputeCPU()
{
    ApplyPendingWindowSize();
    // Material bindings are shared and immutable while a frame is in flight. Rebuild after the edit gesture,
    // using authored values, so UV scaling never compounds or mutates another object's material.
    if (!m_debugUvEdits.empty() && !ImGui::IsAnyItemActive() && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        try
        {
            auto definition = CaptureScene(m_sceneDefinition, *m_pScene, m_renderManager.GetSceneSettings(),
                *m_player, m_gameData, m_sceneFilename, m_sceneFilename);
            for (auto& object : definition.objects)
            {
                const auto edit = m_debugUvEdits.find(object->id);
                if (edit == m_debugUvEdits.end()) continue;
                // UV scale is inherited by instances in the file format. Materialize this one object so
                // its edit can be saved without changing its source or introducing a new schema field.
                object->instanceOf.clear();
                object->textureCoordScale = edit->second;
            }
            auto next = std::make_unique<SceneRoot>();
            auto settings = m_renderManager.GetSceneSettings();
            GameData data;
            InstantiateScene(definition, *next, settings, *m_player, data, m_sceneFilename);
            m_renderManager.GetRenderData().selection.Invalidate(true);
            m_renderManager.GetRenderData().highlights.clear();
            m_pScene->DeleteAllChildren();
            m_renderManager.UninitGameLevelGraphics();
            delete m_pScene;
            m_pScene = next.release();
            m_sceneDefinition = std::move(definition);
            m_gameData = data;
            m_renderManager.ApplySceneSettings(settings);
            m_resetTree = true;
            DebugVectorEditor::Reset();
        }
        catch (const std::exception& error)
        {
            m_sceneError = error.what();
        }
        m_debugUvEdits.clear();
    }
    PIXBeginEvent(TREE_COLOR_DRAW_TEXT, L"Frame begin");
    PIXScopedEvent(TREE_COLOR_DRAW_TEXT, L"ComputeCPU");

    FrameInputData& inputData = m_inputMgr->GetFrameInput(0);

    // While the mouse looks around, the debug UI doesn't see it (Esc frees it).
    if (ImGui::GetCurrentContext())
    {
        auto& flags = ImGui::GetIO().ConfigFlags;
        flags = MouseLookActive() ? flags | ImGuiConfigFlags_NoMouse : flags & ~ImGuiConfigFlags_NoMouse;
    }

    // Shortcuts are skipped only while a debug UI field takes the keyboard; a mouse over the UI doesn't block them.
    if (!ImGui::GetCurrentContext() || !ImGui::GetIO().WantCaptureKeyboard)
    {
        m_player->HandleInput(inputData.key);
        HandleInput(inputData.key);
    }
    else
        m_player->ClearInput();

    m_timer.Tick([&]()
    {
        Update(m_timer);
    });

    PIXEndEvent();  // ComputeCPU
}

void Game::ComputeGPU()
{
    PIXBeginEvent(TREE_COLOR_DRAW_TEXT, L"ComputeGPU");

    // Render the shadow map. DXR replaces the raster image and traces its own shadow rays, so it needs no shadow map,
    // except to show the debug preview.
    if (m_gameData.useShadowMaps && m_settings.m_shadowsEnabled && (!m_settings.m_dxrEnabled || m_settings.m_showShadowBuffer))
    {
        m_renderManager.RenderShadowMap();
    }
}

//--------------------------------------------------------------------------------------
// Render a frame.  May be called twice for stereo rendering
//--------------------------------------------------------------------------------------
void Game::Render(bool oculus)
{
    PIXBeginEvent(TREE_COLOR_DRAW_TEXT, L"Render");

    m_renderManager.GetRenderData().frameStats[FPS_STAT].stat = m_timer.GetFramesPerSecond();

    XMStoreFloat4x4(&m_renderManager.GetRenderData().view, m_player->GetViewMatrix());
    m_renderManager.GetRenderData().eyePos = m_player->GetEyePosition();

    m_renderManager.Render(oculus, m_gameData.useAlphaBlendedRenderTarget, m_gameData.useShadowMaps, m_showHelp,
                           m_renderToSharedTexture, &m_gameData.clearColor.x);

    PIXEndEvent();  // Render
    PIXEndEvent();  // Frame begin
}

void Game::HandleInput(bool key[512])  // WM_KEYDOWN
{
    const char availableKeys[] = { '0', 'G', 'Z', 'P', 'M' , 'H', 'N', 'B', 'R', '1', '2', '3', 'Y', '<', '>', VK_TAB,
        VK_ESCAPE };
    for (char k : availableKeys)
    {
        if (key[k])
        {
            switch (k)
            {
            case ']':
                m_resetTree = true;
                m_loader._currentSeed++;
                key[k] = false;
                break;
            case '[':
                if (m_loader._currentSeed > 0)
                {
                    m_resetTree = true;
                    m_loader._currentSeed--;
                    key[k] = false;
                }
                break;
            case '0':
                // 0 restarts plant growth; Shift+0 restarts everything (scene time too).
                if (key[VK_SHIFT])
                    m_timeStart = 0;
                else
                    m_restartGrowth = true;
                key[k] = false;
                break;
            case VK_ESCAPE:
                // Mouse look on and off: off frees the cursor for the debug UI.
                m_mouseLook = !m_mouseLook;
                key[k] = false;
                break;
            case 'G':
                m_growthPaused = !m_growthPaused;
                key[k] = false;
                break;
            case '>':
                m_timeCurrent += 1.0 / 60.0;
                if (!m_growthPaused) m_growthTime += m_growthSpeed / 60.0;
                break;
            case '<':
                m_timeCurrent -= 1.0 / 60.0;
                if (!m_growthPaused) m_growthTime = __max(0.0, m_growthTime - m_growthSpeed / 60.0);
                break;
            case 'Z':
                m_settings.m_showShadowBuffer = !m_settings.m_showShadowBuffer;
                m_settings.m_showShadowBuffer = m_settings.m_showShadowBuffer;
                key[k] = false;
                break;
            case 'P':
                m_settings.m_paused = !m_settings.m_paused;
                key[k] = false;
                break;
            case 'M':
                m_settings.m_wireframe = !m_settings.m_wireframe;
                m_settings.m_wireframe = m_settings.m_wireframe;
                key[k] = false;
                m_reloadDevice = true;
                break;
            case VK_TAB:
                m_settings.m_showDebugUI = !m_settings.m_showDebugUI;
                key[k] = false;
                break;
            case 'R':
                m_resetTree = true;
                //m_timeStart = 0;
                key[k] = false;
                break;
            case 'N':
                m_advanceScene = true;
                m_advanceSceneAmount = 1;
                key[k] = false;
                break;
            case 'B':
                m_advanceScene = true;
                m_advanceSceneAmount = -1;
                key[k] = false;
                break;
            case '2':
                m_reloadDevice = true;
                break;
            case '3':
                m_rotateLights = !m_rotateLights;
                key[k] = false;
                break;
                //case '1':
            //case '2':
            //case '3':
            //case '4':
            //case '5':
            //case '6':
            //	Select(k - '0');
            //	break;
            }
        }
    }
}
