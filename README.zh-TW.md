[English](README.md) | **台灣繁體中文**

# Decky LSFG-VK

> 這是一個**非官方社群外掛程式**，由獨立開發者維護，**並非** Lossless Scaling 或 lsfg-vk 原作者官方支援的專案。如需技術支援，請前往 [decky-lsfg-vk Discord 頻道](https://discord.gg/TwvHdVucC3)。


<p align="center">
   <img src="assets/decky-lossless-logo.png" alt="decky-lsfg-vk 標誌" width="200"/>
</p>
<p align="center">
   <a href="https://ko-fi.com/B0B71HZTAX" target="_blank" rel="noopener noreferrer">
      <img src="https://ko-fi.com/img/githubbutton_sm.svg" alt="在 Ko-fi 上贊助"/>
   </a>
</p>


Decky LSFG-VK 是一款 Decky 外掛程式，可簡化在 Steam Deck 上安裝 **lsfg-vk**（[Lossless Scaling Frame Generation Vulkan layer](https://lsfg-vk.dev/)）的流程，讓你在 SteamOS、Bazzite 或任何相容於 Decky Loader 的 Linux 平台上，透過對控制器友善的操作介面使用 Lossless Scaling 的影格生成功能。

## 安裝方式

1. 從 [Releases 頁面](https://github.com/xXJSONDeruloXx/decky-lsfg-vk/releases) **下載外掛程式**
   - 將「Decky LSFG-VK.zip」檔案下載到你的 Steam Deck
2. **透過 Decky 手動安裝**：
   - 在遊戲模式（Game Mode）下，前往 Decky Loader 分頁右上角的設定齒輪圖示
   - 開啟「Developer Mode」（開發者模式）
   - 前往「Developer」（開發者）分頁，選擇「Install Plugin from Zip」（從 ZIP 安裝外掛程式）
   - 選擇剛下載的「Decky LSFG-VK.zip」檔案

## 使用方式

1. 在 Steam 上**購買並安裝** [Lossless Scaling](https://store.steampowered.com/app/993090/Lossless_Scaling/)
2. **切換測試分支**：在 Steam 中對 Lossless Scaling 開啟「內容」>「測試版」> 選擇「lsfg-vk」分支，讓 Steam 下載新版本
2. 從 Decky 選單**開啟外掛程式**
3. **點擊「Install lsfg-vk」**，自動設定 lsfg-vk Vulkan 圖層
4. 透過外掛程式介面**調整設定** — 選擇「Default」（預設）或執行中／已設定的遊戲，並調整上游 lsfg-vk 的相關設定
5. 在 Flatpak 分頁中個別**設定 Flatpak 應用程式**，或使用 **Enable all**（全部啟用）與 **Remove all profiles**（移除所有設定檔）
6. **啟動遊戲** — 當遊戲的 Steam AppID 符合已指派的上游設定檔時，影格生成便會自動啟用

### 核心設定

- **FPS Multiplier（FPS 倍率）**：選擇 2x、3x 或 4x 影格生成
- **Flow Scale（光流縮放）**：調整動態估算畫質（數值越低＝效能越好，數值越高＝畫質越好）
- **Performance Mode（效能模式）**：使用較輕量的運算模型（建議大多數遊戲開啟）
- **FP16 Acceleration（FP16 加速）**：在支援的裝置上使用半精度浮點數加速

## 回饋與支援

如需針對個別遊戲回報問題或尋求社群支援，歡迎加入 [decky-lsfg-vk Discord 頻道](https://discord.gg/TwvHdVucC3)

## 致謝

- **[PancakeTAS](https://lsfg-vk.dev/)**：打造 lsfg-vk Vulkan 相容層
- **[Lossless Scaling](https://store.steampowered.com/app/993090/Lossless_Scaling/)** 開發團隊：開發原始的影格生成技術
- **[Deck Wizard](https://www.youtube.com/@DeckWizard)**：提供廣泛的社群支援，包括詳盡的指南、推廣內容、完整的測試與回饋、自訂美術素材以及教學影片。他熱忱的推廣與持續支持對本外掛程式的成功至關重要。
- **Decky Loader** 團隊：提供外掛程式框架
- 社群貢獻者與測試人員提供的寶貴回饋與錯誤回報
