//var TestData={"sequence_id":"0","command":"get_recent_projects","response":[{"path":"D:\\work\\Models\\Toy\\3d-puzzle-cube-model_files\\3d-puzzle-cube.3mf","time":"2022\/3\/24 20:33:10"},{"path":"D:\\work\\Models\\Art\\Carved Stone Vase - remeshed+drainage\\Carved Stone Vase.3mf","time":"2022\/3\/24 17:11:51"},{"path":"D:\\work\\Models\\Art\\Kity & Cat\\Cat.3mf","time":"2022\/3\/24 17:07:55"},{"path":"D:\\work\\Models\\Toy\\鐩村墤.3mf","time":"2022\/3\/24 17:06:02"},{"path":"D:\\work\\Models\\Toy\\minimalistic-dual-tone-whistle-model_files\\minimalistic-dual-tone-whistle.3mf","time":"2022\/3\/22 21:12:22"},{"path":"D:\\work\\Models\\Toy\\spiral-city-model_files\\spiral-city.3mf","time":"2022\/3\/22 18:58:37"},{"path":"D:\\work\\Models\\Toy\\impossible-dovetail-puzzle-box-model_files\\impossible-dovetail-puzzle-box.3mf","time":"2022\/3\/22 20:08:40"}]};

var m_HotModelList=null;

function OnInit()
{
	//-----Official-----
    TranslatePage();
    let pluginTip = document.getElementById("NoPluginText");
    if (pluginTip)
        AppendTemplate(pluginTip, T("plugin_not_detected", "Bambu Network plug-in not detected. Click <a>here</a> to install it."),
                       pluginTip.querySelector("a"));

	InitProjectView();
	InitProjectSort();
	Set_ProjectList_Events();

	SendMsg_GetLoginInfo();
	SendMsg_GetBambuLoginInfo();
	SendMsg_GetRecentFile();
	RequestAllProjects(false);
	SendMsg_GetStaffPick();

	Set_AccountMenu_Event();
	InitNavCollapsed();
}

/*------Project lists: Recently opened and All projects share the item markup and its events------*/
var RightBtnFilePath='';
var sImages = {};        // recent project path -> thumbnail data URL
var m_ProjectThumbs = {}; // All projects path -> thumbnail data URL, "" for none

// Bound once: the lists are re-rendered, so the handlers are delegated from the document.
function Set_ProjectList_Events()
{
	$(document).on("mousedown", ".FileItem", function(e)
	{
		if( e.which == 1 && !$(this).hasClass("Renaming") )
			OnOpenRecentFile( encodeURI($(this).attr('fpath')) );
	});

	$(document).on("contextmenu", ".FileItem", function(e){
		if( $(this).find(".FileActionsMore").length )
			OpenProjectMenu($(this), e.clientX, e.clientY);
		return false;
	});
	$(document).bind("contextmenu",function(e){
		return false;
	});
	$(document).on("mousedown", ".FileActionsMore", function(e){
		if( e.which == 1 )
		{
			let rect=this.getBoundingClientRect();
			OpenProjectMenu($(this).closest(".FileItem"), rect.left, rect.bottom+4);
		}
		return false; // Block events from parent
	});
	$(document).on("click keydown", ".ProjectMenuItem", function(e){
		if( e.type=="keydown" && e.key!=="Enter" && e.key!==" " )
			return;
		OnProjectMenuItem($(this).attr("action"));
		return false;
	});
	$(document).on("mousedown", function(e){
		if( m_ProjectMenuItem && $(e.target).closest("#ProjectMenu").length==0 )
			CloseProjectMenu();
	});
	$(document).on("keydown", function(e){
		if( m_ProjectMenuItem && e.key==="Escape" )
			CloseProjectMenu();
	});
	$("#ContentBoard").on("scroll", CloseProjectMenu);
	// Typing a new name: the item's own handlers must not open the project.
	$(document).on("mousedown click", ".ProjectRenameInput", function(e){
		e.stopPropagation();
	});

	// ORCA file actions
	$(document).on("mousedown", ".FileActions", function(e){
		return false; // Block events on empty area & parent
	});
	$(document).on("mousedown", ".FileActionsReveal", function(e){
		RightBtnFilePath=$(this).attr('fpath');
		if(e.which == 1 && RightBtnFilePath != "")
			OnExploreRecentFile();
		return false; // Block events from parent
	});
	$(document).on("mousedown", ".FileActionsRemove", function(e){
		RightBtnFilePath=$(this).attr('fpath');
		if(e.which == 1)
			OnDeleteRecentFile();
		return false; // Block events from parent
	});

	$(document).on("click", ".FolderChipRemove", function(e){
		var tSend={};
		tSend['sequence_id']=Math.round(new Date() / 1000);
		tSend['command']="homepage_remove_project_folder";
		tSend['data']={ path: $(this).attr('fpath') };
		SendWXMessage( JSON.stringify(tSend) );
		return false;
	});

	if( "ResizeObserver" in window )
		new ResizeObserver(ApplyRecentRowCap).observe(document.getElementById("FileList"));
	else
		$(window).resize(ApplyRecentRowCap);
}

function EscapeHtml( sText )
{
	return String(sText == null ? "" : sText).replace(/[&<>"']/g, function(c) {
		return { "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c];
	});
}

function ParentFolder( sPath )
{
	let n=Math.max(sPath.lastIndexOf('\\'), sPath.lastIndexOf('/'));
	return n>0 ? sPath.substring(0,n) : "";
}

// The last name in a folder path ("D:\\Prints\\Toys" -> "Toys"), or the path itself for a drive root.
function FolderLabel( sPath )
{
	let pParts=sPath.split(/[\\/]+/).filter(function(s) { return s!=""; });
	return pParts.length>1 ? pParts[pParts.length-1] : sPath;
}

// One project as a card (or a row in list view). Recent projects can be removed from the list.
function ProjectItemHtml( OneFile, bRecent )
{
	let sPath=OneFile['path'];
	let sTime=OneFile['time'] || "";
	if( !bRecent && m_ProjectSort=="created" )
		sTime=FormatProjectTime(OneFile['created']);
	let bPublished=OneFile['published'] == '1';
	let bExist=!bRecent || !isNaN(sTime[0]); // a recent file without a time stamp is missing
	let sThumb=bRecent ? (OneFile["image"] || sImages[sPath]) : (sImages[sPath] || m_ProjectThumbs[sPath]);
	// All projects thumbnails are asked for as the cards scroll into view (ObserveProjectThumbnails).
	let bPending=!bRecent && sThumb===undefined && !OneFile['cloud_only'];
	let sPrinter=OneFile['printer'] || "";
	let sTip=sPrinter!="" ? sPath+"\n"+sPrinter : sPath;
	if( OneFile['cloud_only'] )
		sTip+="\n"+T("cloud_only_file", "Stored online. Opening it downloads it.");

	let sBadge=bPublished? '<span class="FilePublishedBadge">'+EscapeHtml(T("published_badge", "PUB"))+'</span>':'';
	let sLogoBadge=bPublished? '<img class="FileLogoBadge" src="../../images/OrcaSlicer_gradient_circle.svg" alt="" />':'';

	return '<div class="FileItem" fpath="'+EscapeHtml(sPath)+'"'+(bPending ? ' thumb="pending"' : '')+'>'+
				'<a class="FileTip" title="'+EscapeHtml(sTip)+'"></a>'+
				'<div class="FileImg"><img src="'+EscapeHtml(sThumb || 'img/d.png')+'" onerror="this.onerror=null;this.src=\'img/d.png\';" alt="" />'+sLogoBadge+'</div>'+
				'<div class="FileNamePack">'+sBadge+'<div class="FileName TextS1">'+EscapeHtml(OneFile['project_name'])+'</div></div>'+
				'<div class="FileLocation">'+EscapeHtml(ParentFolder(sPath))+'</div>'+
				'<div class="FileApps">'+EscapeHtml((OneFile['opened_in'] || []).join(", "))+'</div>'+
				'<div class="FilePrinter">'+EscapeHtml(sPrinter)+'</div>'+
				'<div class="FileSize">'+EscapeHtml(FormatFileSize(OneFile['size']))+'</div>'+
				'<div class="FileDate">'+EscapeHtml(sTime)+'</div>'+
				'<div class="FileActions">'+
					'<div class="FileActionsReveal '+(bExist ? 'ButtonStyleConfirm' : 'ButtonStyleDisabled')+' ButtonTypeWindow" fpath="'+(bExist ? EscapeHtml(sPath) : '')+'" data-i18n="show_in_folder">Show in folder</div>'+
					(bExist ? '<div class="FileActionsMore ButtonStyleRegular ButtonTypeWindow" title="'+EscapeHtml(T("project_actions", "More actions"))+'"><div class="icon16"></div></div>' : '')+
					(bRecent ? '<div class="FileActionsRemove ButtonStyleAlert ButtonTypeWindow" fpath="'+EscapeHtml(sPath)+'"><div class="icon16"></div></div>' : '')+
				'</div>'+
			'</div>';
}

// Seconds since 1970 as the app writes times ("2026-12-03 14:05:09", local time); "" when unknown.
function FormatProjectTime( nSeconds )
{
	if( !nSeconds )
		return "";
	let d=new Date(nSeconds*1000);
	let pad=function(n) { return (n<10 ? "0" : "")+n; };
	return d.getFullYear()+"-"+pad(d.getMonth()+1)+"-"+pad(d.getDate())+" "+pad(d.getHours())+":"+pad(d.getMinutes())+":"+pad(d.getSeconds());
}

function FormatFileSize( nBytes )
{
	if( !nBytes )
		return "";
	let pUnits=["B", "KB", "MB", "GB"];
	let n=0;
	while( nBytes>=1024 && n<pUnits.length-1 ) { nBytes/=1024; n++; }
	return (n==0 ? nBytes : nBytes.toFixed(nBytes<10 ? 1 : 0))+" "+pUnits[n];
}

/*------Card or list view------*/
var PROJECT_VIEW_KEY = "UnifiedHome_ProjectView";

function InitProjectView()
{
	let sView="cards";
	try { sView=localStorage.getItem(PROJECT_VIEW_KEY) || "cards"; } catch (e) {}
	SetProjectView(sView);
}

function SetProjectView( sView )
{
	if( sView!="list" )
		sView="cards";
	$("body").attr("data-view", sView);
	$(".ViewButton").each(function() {
		let bOn=$(this).attr("view")==sView;
		$(this).toggleClass("Selected", bOn).attr("aria-checked", bOn ? "true" : "false");
	});
	// Best effort: the view is a per-machine convenience, not a synced preference.
	try { localStorage.setItem(PROJECT_VIEW_KEY, sView); } catch (e) {}
	ApplyRecentRowCap();
}

// Recently opened shows one row of cards; the rest are under All projects. The list view shows the
// same projects, so switching views keeps them.
function ApplyRecentRowCap()
{
	let list=document.getElementById("FileList");
	if( !list )
		return;
	let nPerRow=Math.max(1, Math.floor((list.clientWidth + 16) / (184 + 16))); // .FileItem width + right margin
	list.querySelectorAll(".FileItem").forEach(function(item, n) {
		item.classList.toggle("OverRow", n >= nPerRow);
	});
}

function SetLoginPanelVisibility(visible) {
  var leftBoard = document.getElementById("LeftBoard");
  leftBoard.style.display = "flex";
}

function HandleStudio( pVal )
{
	let strCmd = pVal['command'];
	
	if (strCmd == "get_recent_projects") {
    ShowRecentFileList(pVal["response"]);
  } else if (strCmd == "all_projects_searching") {
    ShowProjectsSearching(pVal["folders"]);
  } else if (strCmd == "all_projects") {
    ShowAllProjects(pVal["folders"], pVal["projects"]);
  } else if (strCmd == "project_thumbnails") {
    ShowProjectThumbnails(pVal["thumbnails"]);
  } else if (strCmd == "orca_userlogin") {
    SetOrcaLoginInfo(pVal["data"]["avatar"], pVal["data"]["name"], pVal["data"]["account"]);
  } else if (strCmd == "orca_useroffline") {
    SetOrcaUserOffline();
  } else if (strCmd == "studio_bambu_userlogin") {
    SetBambuLoginInfo(pVal["data"]["avatar"], pVal["data"]["name"]);
  } else if (strCmd == "studio_bambu_useroffline") {
    SetBambuUserOffline();
  } else if (strCmd == "studio_set_mallurl") {
    SetMallUrl(pVal["data"]["url"]);
  } else if (strCmd == "studio_clickmenu") {
    let strName = pVal["data"]["menu"];

    GotoMenu(strName);
  } else if (strCmd == "cloud_providers_info") {
    var providers = (pVal["data"] && pVal["data"]["providers"]) || [];

    if (providers.indexOf("bbl") >= 0) {
      $("#BambuCloudSection").show();
    } else {
      SetBambuUserOffline();
      $("#BambuCloudSection").hide();
    }

    // The nav column always shows: it carries the model-site tabs even without Orca Cloud.
    $("#LeftBoard").css("display", "flex");
    let bOrca = providers.indexOf("orca") >= 0;
    $("#OrcaAccount").toggle(bOrca);
    $(".BtnItem[menu='orca_cloud']").toggle(bOrca);
  } else if (strCmd == "network_plugin_installtip") {
    // Bambu Cloud is unreachable without the network plugin, so its row only carries the tip.
    let bMissing = pVal["show"] * 1 == 1;

    $("#NoPluginTip").css("display", bMissing ? "block" : "none");
    $("#BambuAccount").toggleClass("Disabled", bMissing).attr("aria-disabled", bMissing ? "true" : null);
    if (bMissing) SetBambuSectionExpanded(true, false);
  } else if (strCmd == "modelmall_model_advise_get") {
    //alert('hot');
    if (m_HotModelList != null) {
      let SS1 = JSON.stringify(pVal["hits"]);
      let SS2 = JSON.stringify(m_HotModelList);

      if (SS1 == SS2) return;
    }

    m_HotModelList = pVal["hits"];
    ShowStaffPick(m_HotModelList);
  } else if (strCmd == "SetLoginPanelVisibility") {
    SetLoginPanelVisibility(pVal["data"]["visible"]);
  }
}

/*---- OrcaCloud and the model sites open as native panes beside this page, so the shell only
      tracks which pane is open and asks the app to show or hide it (WebViewPanel::set_cloud_mode,
      WebViewPanel::set_model_site). m_PaneMenu is the nav item of the open pane, or "". ----*/
var m_CloudMode=false;
var m_PaneMenu="";

function SetPaneMenu( strMenu )
{
	m_PaneMenu=strMenu;
	m_CloudMode=(strMenu=="orca_cloud");
	$("body").toggleClass("cloud-mode", strMenu!="");

	if( strMenu!="" )
	{
		$(".BtnItem").removeClass("BtnItemSelected");
		$(".BtnItem[menu='"+strMenu+"']").addClass("BtnItemSelected");
	}
}

// Closes whichever native pane is open, telling the app.
function ClosePane()
{
	if( m_PaneMenu=="orca_cloud" )
		SendSimpleCommand("homepage_close_cloud");
	else if( m_PaneMenu!="" )
		SendSimpleCommand("homepage_close_model_site");
	SetPaneMenu("");
}

// Also called by the app (RunScript) when it opens the cloud pane natively.
function SetCloudMode( bOn )
{
	if( bOn )
	{
		if( m_PaneMenu!="orca_cloud" && m_PaneMenu!="" )
			SendSimpleCommand("homepage_close_model_site");
		SetPaneMenu("orca_cloud");
	}
	else if( m_PaneMenu=="orca_cloud" )
		SetPaneMenu("");
}

// Called by the app (RunScript) to restore the highlight after a homepage reload.
function SetModelSiteMode( strSite )
{
	SetPaneMenu(strSite ? "site_"+strSite : "");
}

/*------Collapsible nav column------*/
var NAV_COLLAPSED_KEY = "UnifiedHome_NavCollapsed";

function InitNavCollapsed()
{
	let bCollapsed = false;
	try { bCollapsed = localStorage.getItem(NAV_COLLAPSED_KEY) == "1"; } catch (e) {}
	SetNavCollapsed(bCollapsed);
}

// Shrinks the column to its icons, or restores it. The app is told the new width, because it
// sizes this page to the column while a native pane (OrcaCloud, a model site) is open beside it.
function SetNavCollapsed( bCollapsed )
{
	$("body").toggleClass("nav-collapsed", bCollapsed);
	let btn = $("#NavCollapseBtn");
	btn.attr("aria-expanded", bCollapsed ? "false" : "true");
	btn.attr("title", bCollapsed ? T("expand_sidebar", "Expand sidebar") : T("collapse_sidebar", "Collapse sidebar"));
	try { localStorage.setItem(NAV_COLLAPSED_KEY, bCollapsed ? "1" : "0"); } catch (e) {}

	var tSend={};
	tSend['sequence_id']=Math.round(new Date() / 1000);
	tSend['command']="homepage_nav_collapsed";
	tSend['data']={ collapsed: bCollapsed };
	SendWXMessage( JSON.stringify(tSend) );
}

function ToggleNavCollapsed()
{
	SetNavCollapsed(!$("body").hasClass("nav-collapsed"));
}

function GotoCloud()
{
	SetCloudMode(true);
	SendSimpleCommand("homepage_open_cloud");
}

function GotoModelSite( strSite )
{
	if( m_PaneMenu=="orca_cloud" )
		SendSimpleCommand("homepage_close_cloud");
	SetPaneMenu("site_"+strSite);

	var tSend={};
	tSend['sequence_id']=Math.round(new Date() / 1000);
	tSend['command']="homepage_open_model_site";
	tSend['data']={ site: strSite };
	SendWXMessage( JSON.stringify(tSend) );
}

function GotoMenu( strMenu )
{
	/*---- Any board in the right region means leaving the open pane. ----*/
	if( m_PaneMenu!="" )
		ClosePane();

	let MenuList=$(".BtnItem");
	let nAll=MenuList.length;
	
	for(let n=0;n<nAll;n++)
	{
		let OneBtn=MenuList[n];
		
		if( $(OneBtn).attr("menu")==strMenu )
		{
			$(".BtnItem").removeClass("BtnItemSelected");			
			
			$(OneBtn).addClass("BtnItemSelected");
			
			$("div[board]").hide();
			$("div[board=\'"+strMenu+"\']").show();
		}
	}
}

/*------Account rows------*/

/*----Everything that differs between the two cloud providers lives here----*/
var AccountRows = {
  orca:  { row: "#OrcaAccount",  name: "#UserName",      avatar: "#UserAvatarIcon",  dot: null,
           loginCmd: "homepage_orca_login_or_register",  logoutCmd: "homepage_orca_logout" },
  bambu: { row: "#BambuAccount", name: "#BambuUserName", avatar: "#BambuAvatarIcon", dot: "#BambuStatusDot",
           loginCmd: "homepage_bambu_login_or_register", logoutCmd: "homepage_bambu_logout" }
};

var BAMBU_FOLD_KEY = "OrcaHome_BambuCloudExpanded";

var m_OpenAccountMenu = null;

function SetAccountAvatar(selector, strAvatar) {
  if (strAvatar != null && strAvatar.trim() !== '') {
    if ($(selector).attr("src") !== strAvatar) $(selector).attr("src", strAvatar);
  } else {
    $(selector).removeAttr("src");
  }
}

function OnAvatarLoadError(img) {
  img.removeAttribute("src");  // fall back to the placeholder glyph
}

function SetAccountSignedIn(strProvider, strAvatar, strName, strHandle) {
  var account = AccountRows[strProvider];

  $(account.name).text(strName).attr("title", strName);  /*----long names are ellipsized----*/
  SetAccountAvatar(account.avatar, strAvatar);
  /*----the handle is the one thing the row does not already show----*/
  $(account.row).addClass("SignedIn").data("handle", strHandle !== strName ? strHandle : null);
  $(account.dot).addClass("Online");

  if (m_OpenAccountMenu === strProvider) OpenAccountMenu(strProvider);
}

function SetAccountSignedOut(strProvider) {
  var account = AccountRows[strProvider];

  if (m_OpenAccountMenu === strProvider) CloseAccountMenu();
  $(account.name).text('').removeAttr("title");
  SetAccountAvatar(account.avatar, null);
  $(account.row).removeClass("SignedIn").removeData("handle");
  $(account.dot).removeClass("Online");
}

function OnAccountRowClick(strProvider) {
  var account = AccountRows[strProvider];
  var row = $(account.row);
  if (row.hasClass("Disabled")) return;

  if (!row.hasClass("SignedIn")) {
    CloseAccountMenu();
    SendSimpleCommand(account.loginCmd);
  } else if (m_OpenAccountMenu === strProvider) {
    CloseAccountMenu();
  } else {
    OpenAccountMenu(strProvider);
  }
}

function OpenAccountMenu(strProvider) {
  var account = AccountRows[strProvider];
  var row = $(account.row);
  var top = row[0].offsetTop + row[0].offsetHeight + 6;  /*----read the geometry before writing----*/
  var strHandle = row.data("handle") || "";

  $("#AccountMenuHandle").text(strHandle).css("display", strHandle === "" ? "none" : "block");
  $("#AccountMenu").css("top", top + "px").addClass("Open");
  $(".AccountRow").removeClass("MenuOpen").attr("aria-expanded", "false");
  row.addClass("MenuOpen").attr("aria-expanded", "true");
  m_OpenAccountMenu = strProvider;
}

function CloseAccountMenu() {
  $("#AccountMenu").removeClass("Open");
  $(".AccountRow").removeClass("MenuOpen").attr("aria-expanded", "false");
  m_OpenAccountMenu = null;
}

function OnAccountMenuLogout() {
  var account = AccountRows[m_OpenAccountMenu];
  CloseAccountMenu();
  if (account) SendSimpleCommand(account.logoutCmd);
}

/*----Bambu Cloud is secondary, so its account folds away under the main one----*/
function SetBambuSectionExpanded(bExpanded, bPersist) {
  $("#BambuCloudBody").toggleClass("Expanded", bExpanded);
  $("#BambuAccount").attr("tabindex", bExpanded ? "0" : "-1");  /*----keep the folded row out of the tab order----*/
  $("#BambuCloudHeader").toggleClass("Expanded", bExpanded).attr("aria-expanded", bExpanded ? "true" : "false");
  if (!bExpanded && m_OpenAccountMenu === "bambu") CloseAccountMenu();
  // Best effort: the fold is a per-machine convenience, not a synced preference.
  if (bPersist) { try { localStorage.setItem(BAMBU_FOLD_KEY, bExpanded ? "1" : "0"); } catch (e) {} }
}

function ToggleBambuSection() {
  SetBambuSectionExpanded(!$("#BambuCloudBody").hasClass("Expanded"), true);
}

function Set_AccountMenu_Event() {
  /*----Unified Slicer: both accounts are listed; the Bambu one folds only once the user folds it----*/
  var bExpanded = true;
  try { bExpanded = localStorage.getItem(BAMBU_FOLD_KEY) !== "0"; } catch (e) {}
  SetBambuSectionExpanded(bExpanded, false);

  $(document).mousedown(function (e) {
    if (m_OpenAccountMenu === null) return;
    if ($(e.target).closest("#AccountMenu, .AccountRow").length === 0) CloseAccountMenu();
  });

  $(document).keydown(function (e) {
    if (m_OpenAccountMenu !== null && e.key === "Escape") CloseAccountMenu();
  });

  /*----Enter and Space activate the div-based buttons of this panel----*/
  $(document).on("keydown", "#LoginArea [role=button], #LoginArea [role=menuitem], #NavCollapseBtn, .ViewButton, #ProjectsSortReverse", function (e) {
    if (e.key !== "Enter" && e.key !== " " && e.key !== "Spacebar") return;
    e.preventDefault();
    this.click();
  });
}

function SetMallUrl( strUrl )
{
	$("#MallWeb").prop("src",strUrl);
}


function ShowRecentFileList( pList )
{
	let strHtml='';
	for(let n=0;n<pList.length;n++)
	{
		let OneFile=pList[n];
		if( OneFile["image"] )
			sImages[OneFile['path']]=OneFile["image"];
		strHtml+=ProjectItemHtml(OneFile, true);
	}

	$("#FileList").html(strHtml);
	TranslatePage();   // translate the data-i18n attributes on the freshly inserted cards
	ApplyRecentRowCap();
	UpdateRecentClearBtnDisplay();

	// A project was opened or saved since the last search: its list entry may be new.
	RequestAllProjects(true);
}

/*------A project's menu: rename, move, show in folder------*/
var m_ProjectMenuItem=null; // the .FileItem the menu is for

function OpenProjectMenu( item, nX, nY )
{
	m_ProjectMenuItem=item;
	let menu=$("#ProjectMenu").addClass("Open");
	// Keep it on screen.
	nX=Math.min(nX, window.innerWidth-menu.outerWidth()-8);
	nY=Math.min(nY, window.innerHeight-menu.outerHeight()-8);
	menu.css({ left: Math.max(8, nX)+"px", top: Math.max(8, nY)+"px" });
	menu.find(".ProjectMenuItem").first().focus();
}

function CloseProjectMenu()
{
	$("#ProjectMenu").removeClass("Open");
	m_ProjectMenuItem=null;
}

function OnProjectMenuItem( sAction )
{
	let item=m_ProjectMenuItem;
	CloseProjectMenu();
	if( !item )
		return;
	let sPath=item.attr("fpath");
	if( sAction=="rename" )
		StartRenameProject(item);
	else if( sAction=="move" )
		SendProjectCommand("homepage_move_project", { path: sPath });
	else if( sAction=="reveal" )
	{
		RightBtnFilePath=sPath;
		OnExploreRecentFile();
	}
}

function SendProjectCommand( sCommand, pData )
{
	SendWXMessage(JSON.stringify({ sequence_id: Math.round(new Date() / 1000), command: sCommand, data: pData }));
}

// The name becomes a text box: Enter or leaving it renames the file, Escape keeps the old name.
function StartRenameProject( item )
{
	let label=item.find(".FileName");
	let sOld=label.text();
	let sStem=sOld.replace(/\.3mf$/i, "");
	let input=$('<input class="ProjectRenameInput" type="text" spellcheck="false" />').val(sStem);
	item.addClass("Renaming");
	label.empty().append(input);
	input.focus().select();

	let bDone=false;
	let finish=function(bCommit) {
		if( bDone )
			return;
		bDone=true;
		let sNew=String(input.val() || "").trim();
		item.removeClass("Renaming");
		label.text(sOld); // the lists are sent again once the file is renamed
		if( bCommit && sNew!="" && sNew!=sStem )
			SendProjectCommand("homepage_rename_project", { path: item.attr("fpath"), name: sNew });
	};
	input.on("keydown", function(e) {
		e.stopPropagation();
		if( e.key==="Enter" )
			finish(true);
		else if( e.key==="Escape" )
			finish(false);
	});
	input.on("blur", function() { finish(true); });
}

/*------All projects sort order, remembered per machine like the view------*/
var PROJECT_SORT_KEY = "UnifiedHome_ProjectSort";
var PROJECT_SORT_REVERSE_KEY = "UnifiedHome_ProjectSortReverse";
var m_ProjectSort="modified";
var m_ProjectSortReverse=false;

function InitProjectSort()
{
	let sSort=null, bReverse=false;
	try {
		sSort=localStorage.getItem(PROJECT_SORT_KEY);
		bReverse=localStorage.getItem(PROJECT_SORT_REVERSE_KEY)=="1";
	} catch (e) {}
	if( sSort && $('#ProjectsSort option[value="'+sSort+'"]').length )
		m_ProjectSort=sSort;
	m_ProjectSortReverse=bReverse;
	$("#ProjectsSort").val(m_ProjectSort);
	ShowProjectSort();
}

function ShowProjectSort()
{
	$("body").attr("data-sort", m_ProjectSort);
	$("#ProjectsSortReverse").toggleClass("Reversed", m_ProjectSortReverse).attr("aria-pressed", m_ProjectSortReverse ? "true" : "false");
	try {
		localStorage.setItem(PROJECT_SORT_KEY, m_ProjectSort);
		localStorage.setItem(PROJECT_SORT_REVERSE_KEY, m_ProjectSortReverse ? "1" : "0");
	} catch (e) {}
}

function OnProjectSortChange()
{
	m_ProjectSort=$("#ProjectsSort").val() || "modified";
	ShowProjectSort();
	RenderAllProjects();
}

function ToggleProjectSortReverse()
{
	m_ProjectSortReverse=!m_ProjectSortReverse;
	ShowProjectSort();
	RenderAllProjects();
}

function CompareText( a, b )
{
	return String(a || "").localeCompare(String(b || ""), undefined, { numeric: true, sensitivity: "base" });
}

// Each order's natural direction (newest, largest, A to Z) unless reversed. Projects missing the value
// (never opened, unknown printer or creation date) stay at the end either way.
function SortProjects( pList )
{
	let fnNewest=function(a, b) { return (b['modified'] || 0)-(a['modified'] || 0); };
	let fnName=function(a, b) { return CompareText(a['project_name'], b['project_name']) || fnNewest(a, b); };
	let pOrders={
		modified: { key: fnNewest, then: fnName },
		opened:   { key: function(a, b) { return a['recent_rank']-b['recent_rank']; }, then: fnNewest,
		            missing: function(p) { return !(p['recent_rank']>=0); } },
		created:  { key: function(a, b) { return (b['created'] || 0)-(a['created'] || 0); }, then: fnName,
		            missing: function(p) { return !p['created']; } },
		name:     { key: function(a, b) { return CompareText(a['project_name'], b['project_name']); }, then: fnNewest },
		printer:  { key: function(a, b) { return CompareText(a['printer'], b['printer']); }, then: fnName,
		            missing: function(p) { return !p['printer']; } },
		size:     { key: function(a, b) { return (b['size'] || 0)-(a['size'] || 0); }, then: fnName },
		location: { key: function(a, b) { return CompareText(ParentFolder(a['path']), ParentFolder(b['path'])); }, then: fnName }
	};
	let order=pOrders[m_ProjectSort] || pOrders.modified;
	let nSign=m_ProjectSortReverse ? -1 : 1;
	return pList.slice().sort(function(a, b) {
		if( order.missing )
		{
			let bA=order.missing(a), bB=order.missing(b);
			if( bA!=bB )
				return bA ? 1 : -1;
		}
		return nSign*order.key(a, b) || order.then(a, b);
	});
}

/*------All projects------*/
var m_AllProjects=[];
var m_ProjectFolders=[];
var m_LastProjectsRequest=0;

// bIfStale: skip it when a search started in the last few seconds.
function RequestAllProjects( bIfStale )
{
	let tNow=Date.now();
	if( bIfStale && tNow-m_LastProjectsRequest<15000 )
		return;
	m_LastProjectsRequest=tNow;
	SendSimpleCommand("get_all_projects");
}

function OnRefreshProjects()
{
	m_ProjectThumbs={};
	RequestAllProjects(false);
}

function OnAddProjectFolder()
{
	SendSimpleCommand("homepage_add_project_folder");
}

function ShowProjectFolders( pFolders )
{
	m_ProjectFolders=pFolders || [];
	let strHtml='';
	for(let n=0;n<m_ProjectFolders.length;n++)
	{
		let sFolder=m_ProjectFolders[n];
		strHtml+='<div class="FolderChip" title="'+EscapeHtml(sFolder)+'">'+
					'<div class="FolderChipIcon icon16"></div>'+
					'<div class="FolderChipName">'+EscapeHtml(FolderLabel(sFolder))+'</div>'+
					'<div class="FolderChipRemove" fpath="'+EscapeHtml(sFolder)+'" title="'+EscapeHtml(T("remove_folder", "Remove folder"))+'"><div class="icon16"></div></div>'+
				'</div>';
	}
	if( m_ProjectFolders.length==0 )
		strHtml='<div class="FolderHint">'+EscapeHtml(T("projects_add_folders", "Add the folders where you keep your projects. Projects you opened in this or another Orca-based slicer are listed here too."))+'</div>';
	$("#ProjectFolderChips").html(strHtml);
}

function ShowProjectsSearching( pFolders )
{
	ShowProjectFolders(pFolders);
	$("#ProjectsStatus").show();
}

function ShowAllProjects( pFolders, pProjects )
{
	ShowProjectFolders(pFolders);
	m_AllProjects=pProjects || [];
	$("#ProjectsStatus").hide();
	RenderAllProjects();
}

function RenderAllProjects()
{
	let sFilter=($("#ProjectsSearch").val() || "").trim().toLowerCase();
	let pShown=SortProjects(sFilter=="" ? m_AllProjects : m_AllProjects.filter(function(p) {
		return String(p['project_name'] || "").toLowerCase().indexOf(sFilter) >= 0;
	}));

	let strHtml='<div class="ListHeader">'+
					'<div class="FileImg"></div>'+
					'<div class="FileNamePack" data-i18n="column_name">Name</div>'+
					'<div class="FileLocation" data-i18n="column_location">Location</div>'+
					'<div class="FileApps" data-i18n="column_opened_in">Opened in</div>'+
					'<div class="FilePrinter" data-i18n="column_printer">Printer</div>'+
					'<div class="FileSize" data-i18n="column_size">Size</div>'+
					(m_ProjectSort=="created" ? '<div class="FileDate" data-i18n="column_created">Created</div>'
					                          : '<div class="FileDate" data-i18n="column_modified">Modified</div>')+
					'<div class="FileActions"></div>'+
				'</div>';
	let sGroup=null;
	for(let n=0;n<pShown.length;n++)
	{
		// Sorted by printer: a heading starts each printer's projects.
		if( m_ProjectSort=="printer" && pShown[n]['printer']!==sGroup )
		{
			sGroup=pShown[n]['printer'];
			strHtml+='<div class="ProjectGroup">'+EscapeHtml(sGroup || T("unknown_printer", "Unknown printer"))+'</div>';
		}
		strHtml+=ProjectItemHtml(pShown[n], false);
	}
	$("#ProjectList").html(strHtml).toggle(pShown.length>0);
	TranslatePage();

	$("#ProjectsCount").text(m_AllProjects.length>0 ? m_AllProjects.length : "");
	let sEmpty="";
	if( m_AllProjects.length==0 && m_ProjectFolders.length>0 )
		sEmpty=T("projects_none", "No projects found in these folders.");
	else if( m_AllProjects.length>0 && pShown.length==0 )
		sEmpty=T("projects_no_match", "No projects match your search.");
	$("#ProjectsEmpty").text(sEmpty).toggle(sEmpty!="");

	ObserveProjectThumbnails();
}

/*------All projects thumbnails, asked for in batches as the cards come into view------*/
var m_ThumbObserver=null;
var m_ThumbQueue=[];
var m_ThumbTimer=null;

function ObserveProjectThumbnails()
{
	if( m_ThumbObserver!=null )
		m_ThumbObserver.disconnect();
	let pItems=document.querySelectorAll('#ProjectList .FileItem[thumb="pending"]');
	if( !("IntersectionObserver" in window) )
	{
		Array.prototype.slice.call(pItems, 0, 64).forEach(QueueProjectThumbnail);
		return;
	}
	m_ThumbObserver=new IntersectionObserver(function(entries) {
		entries.forEach(function(entry) {
			if( entry.isIntersecting )
			{
				m_ThumbObserver.unobserve(entry.target);
				QueueProjectThumbnail(entry.target);
			}
		});
	}, { root: document.getElementById("ContentBoard"), rootMargin: "300px" });
	pItems.forEach(function(item) { m_ThumbObserver.observe(item); });
}

function QueueProjectThumbnail( item )
{
	item.setAttribute("thumb", "requested");
	let sPath=item.getAttribute("fpath");
	if( m_ThumbQueue.indexOf(sPath)<0 )
		m_ThumbQueue.push(sPath);
	if( m_ThumbTimer==null )
		m_ThumbTimer=setTimeout(FlushProjectThumbnails, 50);
}

function FlushProjectThumbnails()
{
	m_ThumbTimer=null;
	while( m_ThumbQueue.length>0 )
	{
		var tSend={};
		tSend['sequence_id']=Math.round(new Date() / 1000);
		tSend['command']="homepage_get_project_thumbnails";
		tSend['data']={ paths: m_ThumbQueue.splice(0, 32) };
		SendWXMessage( JSON.stringify(tSend) );
	}
}

function ShowProjectThumbnails( pThumbs )
{
	for( let sPath in pThumbs )
		m_ProjectThumbs[sPath]=pThumbs[sPath];
	document.querySelectorAll('#ProjectList .FileItem[thumb="requested"]').forEach(function(item) {
		let sThumb=m_ProjectThumbs[item.getAttribute("fpath")];
		if( sThumb===undefined )
			return;
		item.removeAttribute("thumb");
		if( sThumb!="" )
			item.querySelector(".FileImg img").src=sThumb;
	});
}

/*
function ShowRecnetFileContextMenu()
{
	$("#recnet_context_menu").offset({top: 10000, left:-10000});
	$('#recnet_context_menu').show();
	
	let ContextMenuWidth=$('#recnet_context_menu').width();
	let ContextMenuHeight=$('#recnet_context_menu').height();
	
    let DocumentWidth=$(document).width();
	let DocumentHeight=$(document).height();

	let RealX=MousePosX;
	let RealY=MousePosY;
	
	if( MousePosX + ContextMenuWidth + 24 >DocumentWidth )
		RealX=DocumentWidth-ContextMenuWidth-24;
	if( MousePosY+ContextMenuHeight+24>DocumentHeight )
		RealY=DocumentHeight-ContextMenuHeight-24;
	
	$("#recnet_context_menu").offset({top: RealY, left:RealX});
}
*/
/*-------RecentFile MX Message------*/
function SendMsg_GetLoginInfo()
{
	var tSend={};
	tSend['sequence_id']=Math.round(new Date() / 1000);
	tSend['command']="get_login_info";
	
	SendWXMessage( JSON.stringify(tSend) );	
}

function SendSimpleCommand(command) {
  var tSend = {};
  tSend['sequence_id'] = Math.round(new Date() / 1000);
  tSend['command'] = command;
  SendWXMessage(JSON.stringify(tSend));
}

function SendMsg_GetOrcaLoginInfo() { SendSimpleCommand("get_orca_login_info"); }


function SendMsg_GetRecentFile()
{
	var tSend={};
	tSend['sequence_id']=Math.round(new Date() / 1000);
	tSend['command']="get_recent_projects";
	
	SendWXMessage( JSON.stringify(tSend) );
}


function OnClickModelDepot()
{
	var tSend={};
	tSend['sequence_id']=Math.round(new Date() / 1000);
	tSend['command']="homepage_modeldepot";
	
	SendWXMessage( JSON.stringify(tSend) );		
}

function OnClickNewProject()
{
	var tSend={};
	tSend['sequence_id']=Math.round(new Date() / 1000);
	tSend['command']="homepage_newproject";
	
	SendWXMessage( JSON.stringify(tSend) );		
}

function OnClickOpenProject()
{
	var tSend={};
	tSend['sequence_id']=Math.round(new Date() / 1000);
	tSend['command']="homepage_openproject";
	
	SendWXMessage( JSON.stringify(tSend) );		
}

function OnOpenRecentFile( strPath )
{
	var tSend={};
	tSend['sequence_id']=Math.round(new Date() / 1000);
	tSend['command']="homepage_open_recentfile";
	tSend['data']={};
	tSend['data']['path']=decodeURI(strPath);
	
	SendWXMessage( JSON.stringify(tSend) );	
}

function OnDeleteRecentFile( )
{
	//Clear in UI
	//$("#recnet_context_menu").hide();
	
	let AllFile=$("#FileList .FileItem");
	let nFile=AllFile.length;
	for(let p=0;p<nFile;p++)
	{
		let pp=AllFile[p].getAttribute("fpath");
		if(pp==RightBtnFilePath)
			$(AllFile[p]).remove();
	}	
	
	ApplyRecentRowCap();
	UpdateRecentClearBtnDisplay();
	
	//Send Msg to C++
	var tSend={};
	tSend['sequence_id']=Math.round(new Date() / 1000);
	tSend['command']="homepage_delete_recentfile";
	tSend['data']={};
	tSend['data']['path']=RightBtnFilePath;
	
	SendWXMessage( JSON.stringify(tSend) );
}

function OnDeleteAllRecentFiles()
{
	$('#FileList').html('');
	UpdateRecentClearBtnDisplay();
	
	var tSend={};
	tSend['sequence_id']=Math.round(new Date() / 1000);
	tSend['command']="homepage_delete_all_recentfile";
	
	SendWXMessage( JSON.stringify(tSend) );
}

function UpdateRecentClearBtnDisplay()
{
    let AllFile=$("#FileList .FileItem");
	let nFile=AllFile.length;	
	if( nFile>0 )
		$("#RecentClearAllBtn").show();
	else
		$("#RecentClearAllBtn").hide();
}




function OnExploreRecentFile( )
{
	var tSend={};
	tSend['sequence_id']=Math.round(new Date() / 1000);
	tSend['command']="homepage_explore_recentfile";
	tSend['data']={};
	tSend['data']['path']=decodeURI(RightBtnFilePath);
	
	SendWXMessage( JSON.stringify(tSend) );	
	
	//$("#recnet_context_menu").hide();
}

// --- Cloud providers ---

function SetOrcaLoginInfo(strAvatar, strName, strAccount) { SetAccountSignedIn("orca", strAvatar, strName, strAccount); }
function SetOrcaUserOffline() { SetAccountSignedOut("orca"); }
function SetBambuLoginInfo(strAvatar, strName) { SetAccountSignedIn("bambu", strAvatar, strName, null); }
function SetBambuUserOffline() { SetAccountSignedOut("bambu"); }

function SendMsg_GetBambuLoginInfo() { SendSimpleCommand("get_bambu_login_info"); }

function BeginDownloadNetworkPlugin()
{
	var tSend={};
	tSend['sequence_id']=Math.round(new Date() / 1000);
	tSend['command']="begin_network_plugin_download";
	
	SendWXMessage( JSON.stringify(tSend) );		
}

function OutputKey(keyCode, isCtrlDown, isShiftDown, isCmdDown) {
	var tSend = {};
	tSend['sequence_id'] = Math.round(new Date() / 1000);
	tSend['command'] = "get_web_shortcut";
	tSend['key_event'] = {};
	tSend['key_event']['key'] = keyCode;
	tSend['key_event']['ctrl'] = isCtrlDown;
	tSend['key_event']['shift'] = isShiftDown;
	tSend['key_event']['cmd'] = isCmdDown;

	SendWXMessage(JSON.stringify(tSend));
}

//-------------User Manual------------

function OpenWikiUrl( strUrl )
{
	var tSend={};
	tSend['sequence_id']=Math.round(new Date() / 1000);
	tSend['command']="userguide_wiki_open";
	tSend['data']={};
	tSend['data']['url']=strUrl;
	
	SendWXMessage( JSON.stringify(tSend) );	
}

//--------------Staff Pick-------
var StaffPickSwiper=null;
function InitStaffPick()
{
	if( StaffPickSwiper!=null )
	{
		StaffPickSwiper.destroy(true,true);
		StaffPickSwiper=null;
	}	
	
	StaffPickSwiper = new Swiper('#HotModel_Swiper.swiper', {
            slidesPerView : 'auto',
		    spaceBetween: 16,
			navigation: {
				nextEl: '.swiper-button-next',
				prevEl: '.swiper-button-prev',
			},
		    slidesPerView : 'auto',
		    slidesPerGroup : 3

			});
}

function SendMsg_GetStaffPick()
{
	var tSend={};
	tSend['sequence_id']=Math.round(new Date() / 1000);
	tSend['command']="modelmall_model_advise_get";
	
	SendWXMessage( JSON.stringify(tSend) );
	
	setTimeout("SendMsg_GetStaffPick()",3600*1000*1);
}

function ShowStaffPick( ModelList )
{
	let PickTotal=ModelList.length;
	if(PickTotal==0)
	{
		$('#HotModelList').html('');
		$('#HotModelArea').hide();
		
		return;
	}
	
	let strPickHtml='';
	for(let a=0;a<PickTotal;a++)
	{
		let OnePickModel=ModelList[a];
		
		let ModelID=OnePickModel['design']['id'];
		let ModelName=OnePickModel['design']['title'];
		let ModelCover=OnePickModel['design']['cover']+'?image_process=resize,w_200/format,webp';
		
		let DesignerName=OnePickModel['design']['designCreator']['name'];
		let DesignerAvatar=OnePickModel['design']['designCreator']['avatar']+'?image_process=resize,w_32/format,webp';
		
		strPickHtml+='<div class="HotModelPiece swiper-slide"  onClick="OpenOneStaffPickModel('+ModelID+')" >'+
			    '<div class="HotModel_Designer_Info"><img src="'+DesignerAvatar+'" /><span class="TextS2">'+DesignerName+'</span></div>'+
				'	<div class="HotModel_PrevBlock"><img class="HotModel_PrevImg" src="'+ModelCover+'" /></div>'+
				'	<div  class="HotModel_NameText TextS1" title="'+ModelName+'">'+ModelName+'</div>'+
				'</div>';
	}
	
	$('#HotModelList').html(strPickHtml);
	InitStaffPick();
	$('#HotModelArea').show();
}

function OpenOneStaffPickModel( ModelID )
{
	//alert(ModelID);
	var tSend={};
	tSend['sequence_id']=Math.round(new Date() / 1000);
	tSend['command']="modelmall_model_open";
	tSend['data']={};
	tSend['data']['id']=ModelID;
	
	SendWXMessage( JSON.stringify(tSend) );		
}


//---------------Global-----------------
window.postMessage = HandleStudio;

