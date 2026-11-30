#include "LilaLinkPlume.h"

#include "LilaLinkLog.h"
#include "LilaLinkMaterialFunction.h"
#include "LilaLinkMethods.h"

#include "AssetImportTask.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "Components/HeterogeneousVolumeComponent.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Editor.h"
#include "EditorFramework/AssetImportData.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Factories/MaterialInstanceConstantFactoryNew.h"
#include "IAssetTools.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "MaterialEditingLibrary.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionBlackBody.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionConstant4Vector.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionDepthFade.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionParticleColor.h"
#include "Materials/MaterialExpressionParticleRelativeTime.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionSparseVolumeTextureSample.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTime.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Misc/Paths.h"
#include "NiagaraEditorUtilities.h"
#include "NiagaraEmitter.h"
#include "NiagaraScript.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemFactoryNew.h"
#include "OpenVDBImportOptions.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ScopedTransaction.h"
#include "SparseVolumeTexture/SparseVolumeTexture.h"
#include "SparseVolumeTextureFactory.h"
#include "UObject/StrongObjectPtr.h"

#define LOCTEXT_NAMESPACE "LilaLinkPlume"

namespace LilaLink
{
namespace
{
constexpr int32 PlumeVersion = 1;
const TCHAR* PlumeTag = TEXT("Lila Plume v");
constexpr int32 MotionVersion = 2;
const TCHAR* MotionTag = TEXT("Lila Flipbook Motion v");
const TCHAR* DefaultFolder = TEXT("/Game/Lila/Plume");

double Num(const TSharedPtr<FJsonObject>& O, const TCHAR* Key, double Fallback)
{
	double V = Fallback;
	O->TryGetNumberField(Key, V);
	return V;
}

bool ReadVec(const TArray<TSharedPtr<FJsonValue>>* A, FVector& Out)
{
	if (!A || A->Num() < 3)
	{
		return false;
	}
	Out = FVector((*A)[0]->AsNumber(), (*A)[1]->AsNumber(), (*A)[2]->AsNumber());
	return true;
}

bool ReadVec(const TSharedPtr<FJsonObject>& O, const TCHAR* Key, FVector& Out)
{
	const TArray<TSharedPtr<FJsonValue>>* A = nullptr;
	return O->TryGetArrayField(Key, A) && ReadVec(A, Out);
}

FLinearColor Color(const TSharedPtr<FJsonObject>& O, const TCHAR* Key, const FLinearColor& Fallback)
{
	FVector V;
	return ReadVec(O, Key, V) ? FLinearColor(float(V.X), float(V.Y), float(V.Z)) : Fallback;
}

TSharedPtr<FJsonValue> Strings(const TArray<FString>& List)
{
	TArray<TSharedPtr<FJsonValue>> Out;
	for (const FString& S : List)
	{
		Out.Add(MakeShared<FJsonValueString>(S));
	}
	return MakeShared<FJsonValueArray>(Out);
}

template <class T> T* AssetAt(const FString& Folder, const FString& Name)
{
	return LoadObject<T>(nullptr, *(Folder / Name + TEXT(".") + Name), nullptr, LOAD_NoWarn | LOAD_Quiet);
}

UMaterialInstanceConstant* InstanceOf(UMaterialInterface* Parent, const FString& Folder, const FString& Name)
{
	UMaterialInstanceConstant* Instance = AssetAt<UMaterialInstanceConstant>(Folder, Name);
	if (!Instance)
	{
		UMaterialInstanceConstantFactoryNew* Factory = NewObject<UMaterialInstanceConstantFactoryNew>(GetTransientPackage());
		Factory->InitialParent = Parent;
		Instance = Cast<UMaterialInstanceConstant>(FAssetToolsModule::GetModule().Get().CreateAsset(Name, Folder, UMaterialInstanceConstant::StaticClass(), Factory));
	}
	else if (Instance->Parent != Parent)
	{
		Instance->SetParentEditorOnly(Parent);
	}
	return Instance;
}

int32 VersionOf(const UMaterialFunction* Function, const TCHAR* Tag)
{
	for (UMaterialExpression* E : Function->GetExpressions())
	{
		if (const UMaterialExpressionCustom* C = Cast<UMaterialExpressionCustom>(E); C && C->Description.StartsWith(Tag))
		{
			return FCString::Atoi(*C->Description.RightChop(FCString::Strlen(Tag)));
		}
	}
	return 0;
}

FCustomOutput ExtraOutput(const TCHAR* Name, ECustomMaterialOutputType Type)
{
	FCustomOutput O;
	O.OutputName = Name;
	O.OutputType = Type;
	return O;
}

UMaterialExpressionCustom* CustomNode(FFunctionGraph& G, ECustomMaterialOutputType Type, const TCHAR* Code,
	std::initializer_list<TPair<const TCHAR*, UMaterialExpression*>> Wires, int32 X, std::initializer_list<FCustomOutput> Extra = {})
{
	auto* E = G.New<UMaterialExpressionCustom>(X);
	E->Code = Code;
	E->OutputType = Type;
	E->Inputs.Reset();
	for (const TPair<const TCHAR*, UMaterialExpression*>& W : Wires)
	{
		FCustomInput& In = E->Inputs.AddDefaulted_GetRef();
		In.InputName = W.Key;
		In.Input.Connect(0, W.Value);
	}
	E->AdditionalOutputs = TArray<FCustomOutput>(Extra);
	E->RebuildOutputs();
	return E;
}

/**
 * MF_LilaPlume: Lila's smoke and fire in Unreal's Volume domain terms. Attributes is a plume texture's sample: density,
 * flame and temperature. Heat h (the flame, or the temperature over TemperatureRange) gives off
 * FireTint * FireIntensity * blackbody(h * FireTemperature) * h^4.
 */
void BuildPlumeFunction(UMaterialFunction* Function)
{
	FFunctionGraph G(Function, TEXT("Lila Plume: smoke and fire from Lila as the Albedo, Extinction and Emissive a Volume-domain material takes, for "
									"Heterogeneous Volumes. Sample the plume's Sparse Volume Texture into Attributes."));
	const TCHAR* Smoke = TEXT("Smoke");
	const TCHAR* Fire = TEXT("Fire");
	auto* Zero = G.New<UMaterialExpressionConstant4Vector>(-1500);
	Zero->Constant = FLinearColor(0.0f, 0.0f, 0.0f, 0.0f);
	UMaterialExpression* Attributes = G.Input(TEXT("Attributes"), FunctionInput_Vector4, Zero, TEXT("The plume texture's Attributes A: R density, G flame, B temperature."));
	UMaterialExpression* Scale = G.ScalarInput(TEXT("DensityScale"), 0.01f, Smoke, TEXT("Extinction per cm at density 1."));
	UMaterialExpression* Voxel = G.ScalarInput(TEXT("VoxelSize"), 1.0f, Smoke, TEXT("A voxel's size in cm: Heterogeneous Volumes march in voxels, not cm."));
	UMaterialExpression* Scatter = G.VectorInput(TEXT("ScatterColor"), FLinearColor(0.8f, 0.8f, 0.8f), Smoke, TEXT("Light scattered, per unit of density."));
	UMaterialExpression* Absorb = G.VectorInput(TEXT("AbsorptionColor"), FLinearColor::Black, Smoke, TEXT("Light absorbed, per unit of density."));
	UMaterialExpression* Source = G.ScalarInput(TEXT("FireSource"), 0.0f, Fire, TEXT("0 burns by the flame channel, 1 by the temperature channel."));
	UMaterialExpression* Range = G.ScalarInput(TEXT("TemperatureRange"), 1.0f, Fire, TEXT("The temperature that is full heat, when FireSource is 1."));
	UMaterialExpression* Intensity = G.ScalarInput(TEXT("FireIntensity"), 1.0f, Fire, TEXT("Light given off per cm at full heat."));
	UMaterialExpression* Kelvin = G.ScalarInput(TEXT("FireTemperature"), 1800.0f, Fire, TEXT("Kelvin at full heat."));
	UMaterialExpression* Tint = G.VectorInput(TEXT("FireTint"), FLinearColor::White, Fire, TEXT("Multiplies the fire's colour."));

	UMaterialExpressionCustom* Heat = CustomNode(G, CMOT_Float1, TEXT("return saturate(Source > 0.5 ? Attr.b / max(Range, 1e-5) : Attr.g);"),
		{{TEXT("Attr"), Attributes}, {TEXT("Source"), Source}, {TEXT("Range"), Range}}, -900);
	Heat->Description = FString::Printf(TEXT("%s%d"), PlumeTag, PlumeVersion);
	UMaterialExpressionCustom* HeatKelvin = CustomNode(G, CMOT_Float1, TEXT("return H * T;"), {{TEXT("H"), Heat}, {TEXT("T"), Kelvin}}, -650);
	auto* BlackBody = G.New<UMaterialExpressionBlackBody>(-400);
	BlackBody->Temp.Connect(0, HeatKelvin);
	// BlackBody carries (0.0004 * h * T)^4; dividing by (0.0004 * T)^4 leaves its colour times h^4.
	UMaterialExpressionCustom* Emissive = CustomNode(G, CMOT_Float3, TEXT("return Voxel * Tint * Intensity * Body / pow(0.0004 * max(T, 1.0), 4.0);"),
		{{TEXT("Voxel"), Voxel}, {TEXT("Tint"), Tint}, {TEXT("Intensity"), Intensity}, {TEXT("Body"), BlackBody}, {TEXT("T"), Kelvin}}, -150);
	UMaterialExpressionCustom* Albedo = CustomNode(G, CMOT_Float3, TEXT("return S / max(S + A, 1e-5);"), {{TEXT("S"), Scatter}, {TEXT("A"), Absorb}}, -400);
	UMaterialExpressionCustom* Extinction = CustomNode(G, CMOT_Float3, TEXT("return max(Attr.r, 0.0) * K * Voxel * (S + A);"),
		{{TEXT("Attr"), Attributes}, {TEXT("K"), Scale}, {TEXT("Voxel"), Voxel}, {TEXT("S"), Scatter}, {TEXT("A"), Absorb}}, -400);
	G.Output(Albedo, TEXT("Albedo"), TEXT("To Base Color."));
	G.Output(Extinction, TEXT("Extinction"), TEXT("To Subsurface Color (a Volume-domain material's extinction)."));
	G.Output(Emissive, TEXT("Emissive"), TEXT("To Emissive Color."));
	G.Finish();
}

/** M_LilaPlume: Volume domain for Heterogeneous Volumes, the Plume texture parameter sampled into MF_LilaPlume. */
void BuildPlumeMaterial(UMaterial* Material, UMaterialFunction* Function, USparseVolumeTexture* Default, TArray<FString>& OutWarnings)
{
	Material->MaterialDomain = MD_Volume;
	Material->SetUsageByFlag(MATUSAGE_HeterogeneousVolumes, true);
	Material->BlendMode = BLEND_Additive;
	// Unlit would drop the extinction.
	Material->SetShadingModel(MSM_DefaultLit);
	UMaterialExpressionMaterialFunctionCall* Call = ResetToFunctionCall(Material, Function);
	if (!ConnectFunctionOutputs(Call, {{TEXT("Albedo"), MP_BaseColor}, {TEXT("Extinction"), MP_SubsurfaceColor}, {TEXT("Emissive"), MP_EmissiveColor}}))
	{
		OutWarnings.Add(TEXT("Could not wire MF_LilaPlume's outputs into M_LilaPlume"));
	}
	auto* Grid = Cast<UMaterialExpressionSparseVolumeTextureSampleParameter>(
		UMaterialEditingLibrary::CreateMaterialExpression(Material, UMaterialExpressionSparseVolumeTextureSampleParameter::StaticClass(), -900, -200));
	Grid->ParameterName = TEXT("Plume");
	Grid->SparseVolumeTexture = Default;
	if (!UMaterialEditingLibrary::ConnectMaterialExpressions(Grid, TEXT(""), Call, TEXT("Attributes")))
	{
		OutWarnings.Add(TEXT("Could not wire the plume texture into MF_LilaPlume"));
	}
	Material->PostEditChange();
	Material->MarkPackageDirty();
}

USparseVolumeTexture* MasterTexture(const UMaterial* Material)
{
	for (UMaterialExpression* E : Material->GetExpressions())
	{
		if (const auto* P = Cast<UMaterialExpressionSparseVolumeTextureSampleParameter>(E))
		{
			return P->SparseVolumeTexture;
		}
	}
	return nullptr;
}

FMaterialPair PlumeMaterials(USparseVolumeTexture* Default, TArray<FString>& OutCreated, TArray<FString>& OutWarnings)
{
	FString Error;
	const FMaterialPair Pair = FindOrCreateMaterialPair(MastersFolderPath(), TEXT("MF_LilaPlume"), TEXT("M_LilaPlume"), Error);
	if (!Pair.Material)
	{
		OutWarnings.Add(Error);
		return Pair;
	}
	USparseVolumeTexture* Current = MasterTexture(Pair.Material);
	if (Pair.bCreated || VersionOf(Pair.Function, PlumeTag) < PlumeVersion || !Current)
	{
		BuildPlumeFunction(Pair.Function);
		BuildPlumeMaterial(Pair.Material, Pair.Function, Current ? Current : Default, OutWarnings);
		OutCreated.AddUnique(Pair.Function->GetPathName());
		OutCreated.AddUnique(Pair.Material->GetPathName());
	}
	return Pair;
}

struct FPlumeImport
{
	UAnimatedSparseVolumeTexture* Texture = nullptr;
	/** Lowest voxel of the sequence's active bounds: where the texture starts in the grid. */
	FVector BoundsMin = FVector::ZeroVector;
	TSharedRef<FJsonObject> Channels = MakeShared<FJsonObject>();
};

bool ImportSequence(const TArray<FString>& Files, const FString& Folder, const FString& AssetName, const TSharedPtr<FJsonObject>& Grids,
	FPlumeImport& Out, TArray<FString>& OutWarnings, FString& OutError)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(LilaLinkPlume::ImportSequence);

	TStrongObjectPtr<UOpenVDBImportOptionsObject> Options(NewObject<UOpenVDBImportOptionsObject>(GetTransientPackage()));
	FOpenVDBPreviewData& Preview = Options->PreviewData;
	if (!LoadOpenVDBPreviewData(Files[0], &Preview))
	{
		OutError = TEXT("placePlume: cannot read ") + Files[0];
		return false;
	}
	Preview.LoadedFile.Empty();
	Preview.SequenceFilenames = Files;
	FOpenVDBImportOptions& Import = Preview.DefaultImportOptions;
	Import.bIsSequence = true;
	for (FOpenVDBSparseVolumeAttributesDesc& A : Import.Attributes)
	{
		A.Format = ESparseVolumeAttributesFormat::Float16;
		for (FOpenVDBSparseVolumeComponentMapping& M : A.Mappings)
		{
			M = FOpenVDBSparseVolumeComponentMapping();
		}
	}
	struct FSlot
	{
		const TCHAR* Key;
		const TCHAR* Grid;
		const TCHAR* Channel;
	};
	const FSlot Slots[] = {{TEXT("density"), TEXT("density"), TEXT("A.R")}, {TEXT("flame"), TEXT("flames"), TEXT("A.G")},
		{TEXT("temperature"), TEXT("temperature"), TEXT("A.B")}};
	const FOpenVDBGridInfo* First = nullptr;
	for (int32 K = 0; K < 3; ++K)
	{
		const FSlot& S = Slots[K];
		FString Wanted = S.Grid;
		if (Grids)
		{
			Grids->TryGetStringField(S.Key, Wanted);
		}
		const FOpenVDBGridInfo* Found = Preview.GridInfo.FindByPredicate(
			[&Wanted](const FOpenVDBGridInfo& G) { return G.Name == Wanted && G.NumComponents == 1 && G.Type != EOpenVDBGridType::Unknown; });
		if (!Found)
		{
			OutWarnings.Add(FString::Printf(TEXT("%s has no %s grid named %s"), *Files[0], S.Key, *Wanted));
			continue;
		}
		Import.Attributes[0].Mappings[K].SourceGridIndex = int32(Found->Index);
		Import.Attributes[0].Mappings[K].SourceComponentIndex = 0;
		Out.Channels->SetStringField(S.Key, S.Channel);
		First = First ? First : Found;
	}
	if (!First)
	{
		OutError = TEXT("placePlume: none of the named grids are in ") + Files[0];
		return false;
	}
	const FTransform GridTransform = First->Transform;

	TStrongObjectPtr<UAssetImportTask> Task(NewObject<UAssetImportTask>(GetTransientPackage()));
	Task->Filename = Files[0];
	Task->bAutomated = true;
	Task->Options = Options.Get();
	TStrongObjectPtr<USparseVolumeTextureFactory> Factory(NewObject<USparseVolumeTextureFactory>(GetTransientPackage()));
	Factory->SetAssetImportTask(Task.Get());

	const FString PackageName = Folder / AssetName;
	UObject* Existing = AssetAt<UObject>(Folder, AssetName);
	if (Existing && !Existing->IsA<UAnimatedSparseVolumeTexture>())
	{
		OutError = FString::Printf(TEXT("placePlume: %s exists and is no animated Sparse Volume Texture"), *Existing->GetPathName());
		return false;
	}
	if (UAnimatedSparseVolumeTexture* Old = Cast<UAnimatedSparseVolumeTexture>(Existing))
	{
		Old->AssetImportData->UpdateFilenameOnly(Files[0]);
		if (Factory->Reimport(Old) != EReimportResult::Succeeded)
		{
			OutError = TEXT("placePlume: Unreal could not reimport ") + PackageName + TEXT("; see the editor log");
			return false;
		}
		Out.Texture = AssetAt<UAnimatedSparseVolumeTexture>(Folder, AssetName);
	}
	else
	{
		UPackage* Package = CreatePackage(*PackageName);
		bool bCancelled = false;
		// The factory names the asset after the file it is given; the frames come from the options, so this one is never read.
		const FString Alias = FPaths::GetPath(Files[0]) / AssetName + TEXT("_0000.vdb");
		Out.Texture = Cast<UAnimatedSparseVolumeTexture>(Factory->FactoryCreateFile(UAnimatedSparseVolumeTexture::StaticClass(), Package, FName(*AssetName),
			RF_Public | RF_Standalone | RF_Transactional, Alias, nullptr, GWarn, bCancelled));
		if (Out.Texture)
		{
			Out.Texture->AssetImportData->UpdateFilenameOnly(Files[0]);
			FAssetRegistryModule::AssetCreated(Out.Texture);
		}
	}
	if (!Out.Texture)
	{
		OutError = TEXT("placePlume: Unreal made no animated Sparse Volume Texture from ") + Files[0] + TEXT("; see the editor log");
		return false;
	}
	// Hands the frames to the streaming manager; until then the texture samples as empty.
	Out.Texture->PostEditChange();
	Out.Texture->MarkPackageDirty();
	// The frame transform is the grid's, moved to the lowest active voxel.
	const FVector Offset = Out.Texture->GetFrameTransform().GetTranslation() - GridTransform.GetTranslation();
	const FVector Scale = GridTransform.GetScale3D();
	for (int32 K = 0; K < 3; ++K)
	{
		Out.BoundsMin[K] = FMath::IsNearlyZero(Scale[K]) ? 0.0 : FMath::RoundToDouble(Offset[K] / Scale[K]);
	}
	return true;
}

TSharedPtr<FJsonValue> PlacePlume(const TSharedPtr<FJsonObject>& Params, FString& OutError)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(LilaLinkPlume::PlacePlume);

	TArray<FString> Files;
	FString Name;
	Params->TryGetStringArrayField(TEXT("files"), Files);
	if (Files.IsEmpty() || !Params->TryGetStringField(TEXT("name"), Name))
	{
		OutError = TEXT("placePlume: give files and name");
		return nullptr;
	}
	for (FString& File : Files)
	{
		FPaths::NormalizeFilename(File);
		if (!FPaths::FileExists(File))
		{
			OutError = TEXT("placePlume: no file ") + File;
			return nullptr;
		}
	}
	FString Folder, Label = Name, FireGrid = TEXT("flames");
	if (!Params->TryGetStringField(TEXT("folder"), Folder) || Folder.IsEmpty())
	{
		Folder = DefaultFolder;
	}
	Params->TryGetStringField(TEXT("label"), Label);
	Params->TryGetStringField(TEXT("fireGrid"), FireGrid);
	FVector Centre, Resolution;
	const TArray<TSharedPtr<FJsonValue>>* Axes = nullptr;
	FMatrix GridToWorld = FMatrix::Identity;
	bool bPlaced = ReadVec(Params, TEXT("centre"), Centre) && ReadVec(Params, TEXT("resolution"), Resolution)
		&& Params->TryGetArrayField(TEXT("axes"), Axes) && Axes->Num() == 3;
	for (int32 K = 0; bPlaced && K < 3; ++K)
	{
		FVector Axis = FVector::ZeroVector;
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		bPlaced = (*Axes)[K]->TryGetArray(Values) && ReadVec(Values, Axis);
		GridToWorld.SetAxis(K, Axis);
	}
	if (!bPlaced)
	{
		OutError = TEXT("placePlume: give centre, resolution and three axes");
		return nullptr;
	}
	UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
	if (!World)
	{
		OutError = TEXT("placePlume: no level is open");
		return nullptr;
	}

	TArray<FString> Created, Warnings;
	const TSharedPtr<FJsonObject>* Grids = nullptr;
	Params->TryGetObjectField(TEXT("grids"), Grids);
	FPlumeImport Import;
	if (!ImportSequence(Files, Folder, TEXT("SVT_") + Name, Grids ? *Grids : nullptr, Import, Warnings, OutError))
	{
		return nullptr;
	}
	Created.AddUnique(Import.Texture->GetPathName());
	const FMaterialPair Pair = PlumeMaterials(Import.Texture, Created, Warnings);
	UMaterialInstanceConstant* Instance = Pair.Material ? InstanceOf(Pair.Material, Folder, TEXT("MI_") + Name) : nullptr;
	if (!Instance)
	{
		OutError = TEXT("placePlume: no material for the plume: ") + FString::Join(Warnings, TEXT("; "));
		return nullptr;
	}
	auto Scalar = [&](const TCHAR* Parameter, double Value) {
		Instance->SetScalarParameterValueEditorOnly(FMaterialParameterInfo(Parameter), float(Value));
	};
	auto Vector = [&](const TCHAR* Parameter, const FLinearColor& Value) {
		Instance->SetVectorParameterValueEditorOnly(FMaterialParameterInfo(Parameter), Value);
	};
	Instance->SetSparseVolumeTextureParameterValueEditorOnly(FMaterialParameterInfo(TEXT("Plume")), Import.Texture);
	Scalar(TEXT("DensityScale"), Num(Params, TEXT("densityScale"), 0.01));
	Scalar(TEXT("VoxelSize"), FMath::Pow(FMath::Abs(GridToWorld.RotDeterminant()), 1.0 / 3.0));
	Vector(TEXT("ScatterColor"), Color(Params, TEXT("scatterColor"), FLinearColor(0.8f, 0.8f, 0.8f)));
	Vector(TEXT("AbsorptionColor"), Color(Params, TEXT("absorptionColor"), FLinearColor::Black));
	Scalar(TEXT("FireSource"), FireGrid == TEXT("temperature") ? 1.0 : 0.0);
	Scalar(TEXT("FireIntensity"), Num(Params, TEXT("fireIntensity"), 1.0));
	Scalar(TEXT("FireTemperature"), Num(Params, TEXT("fireTemperature"), 1800.0));
	Vector(TEXT("FireTint"), Color(Params, TEXT("fireTint"), FLinearColor::White));
	Scalar(TEXT("TemperatureRange"), Num(Params, TEXT("temperatureRange"), 1.0));
	Instance->PostEditChange();
	Instance->MarkPackageDirty();
	Created.AddUnique(Instance->GetPathName());
	if (Num(Params, TEXT("anisotropy"), 0.0) != 0.0)
	{
		Warnings.Add(TEXT("Heterogeneous Volumes scatter evenly in every direction, so anisotropy is not applied"));
	}

	const FScopedTransaction Transaction(LOCTEXT("PlacePlume", "Lila Plume"));
	AHeterogeneousVolume* Actor = nullptr;
	for (TActorIterator<AHeterogeneousVolume> It(World); It; ++It)
	{
		if (It->GetActorLabel() == Label)
		{
			Actor = *It;
			break;
		}
	}
	if (!Actor)
	{
		Actor = World->SpawnActor<AHeterogeneousVolume>();
		if (Actor)
		{
			Actor->SetActorLabel(Label);
		}
	}
	UHeterogeneousVolumeComponent* C = Actor ? Actor->FindComponentByClass<UHeterogeneousVolumeComponent>() : nullptr;
	if (!C)
	{
		OutError = TEXT("placePlume: the level took no HeterogeneousVolume");
		return nullptr;
	}
	Actor->Modify();
	C->Modify();
	// The component applies the texture's frame transform before the actor's, so the actor's divides it out.
	const FTransform Frame = Import.Texture->GetFrameTransform();
	GridToWorld.SetOrigin(Centre + FVector(GridToWorld.TransformVector(Import.BoundsMin - Resolution * 0.5)));
	Actor->SetActorTransform(FTransform(Frame.ToMatrixWithScale().Inverse() * GridToWorld));
	C->bPivotAtCentroid = false;
	C->SetMaterial(0, Instance);
	C->StartFrame = 0.0f;
	C->EndFrame = float(Import.Texture->GetNumFrames() - 1);
	C->Frame = 0.0f;
	C->FrameRate = float(Num(Params, TEXT("frameRate"), 24.0));
	C->bPlaying = true;
	C->bLooping = true;
	C->FrameTransform = Frame;
	C->VolumeResolution = Import.Texture->GetVolumeResolution();
	C->UpdateBounds();
	C->MarkRenderStateDirty();

	TArray<FString> SaveErrors;
	SaveAssetPaths(Created, SaveErrors);
	Warnings.Append(SaveErrors);
	for (const FString& W : Warnings)
	{
		UE_LOG(LogLilaLink, Warning, TEXT("placePlume: %s"), *W);
	}
	TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
	Out->SetStringField(TEXT("actor"), Actor->GetActorLabel());
	Out->SetStringField(TEXT("texture"), Import.Texture->GetPathName());
	Out->SetStringField(TEXT("material"), Instance->GetPathName());
	Out->SetNumberField(TEXT("frames"), Import.Texture->GetNumFrames());
	Out->SetNumberField(TEXT("startFrame"), Num(Params, TEXT("startFrame"), 0.0));
	Out->SetObjectField(TEXT("channels"), Import.Channels);
	Out->SetField(TEXT("warnings"), Strings(Warnings));
	return MakeShared<FJsonValueObject>(Out);
}

UTexture2D* SmallTexture(const TCHAR* Name, uint8 Level, uint8 Alpha, bool bSrgb, TArray<FString>& OutCreated)
{
	const FString Folder = MastersFolderPath();
	if (UTexture2D* Existing = AssetAt<UTexture2D>(Folder, Name))
	{
		return Existing;
	}
	UPackage* Package = CreatePackage(*(Folder / Name));
	UTexture2D* Texture = NewObject<UTexture2D>(Package, Name, RF_Public | RF_Standalone | RF_Transactional);
	TArray<uint8> Pixels;
	Pixels.Init(Level, 4 * 4 * 4);
	for (int32 K = 3; K < Pixels.Num(); K += 4)
	{
		Pixels[K] = Alpha;
	}
	Texture->Source.Init(4, 4, 1, 1, TSF_BGRA8, Pixels.GetData());
	Texture->SRGB = bSrgb;
	Texture->CompressionSettings = bSrgb ? TC_Default : TC_VectorDisplacementmap;
	Texture->PostEditChange();
	FAssetRegistryModule::AssetCreated(Texture);
	Package->MarkPackageDirty();
	OutCreated.AddUnique(Texture->GetPathName());
	return Texture;
}

UTexture2D* ImportSheet(const FString& File, const FString& Folder, const FString& Name, bool bSrgb, TArray<FString>& OutCreated, FString& OutError)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(LilaLinkPlume::ImportSheet);

	FImage Image;
	if (!FImageUtils::LoadImage(*File, Image))
	{
		OutError = TEXT("plumeFlipbook: could not read ") + File;
		return nullptr;
	}
	const bool bFloat = ERawImageFormat::IsHDR(Image.Format);
	if (bSrgb && bFloat)
	{
		Image.ChangeFormat(ERawImageFormat::BGRA8, EGammaSpace::sRGB);
	}
	UTexture2D* Texture = AssetAt<UTexture2D>(Folder, Name);
	const bool bCreated = !Texture;
	if (bCreated)
	{
		UPackage* Package = CreatePackage(*(Folder / Name));
		Texture = NewObject<UTexture2D>(Package, FName(*Name), RF_Public | RF_Standalone | RF_Transactional);
	}
	Texture->Modify();
	Texture->PreEditChange(nullptr);
	Texture->Source.Init(Image);
	Texture->SRGB = bSrgb;
	Texture->CompressionSettings = bSrgb ? TC_Default : bFloat ? TC_HDR : TC_VectorDisplacementmap;
	Texture->LODGroup = TEXTUREGROUP_Effects;
	Texture->AddressX = TA_Clamp;
	Texture->AddressY = TA_Clamp;
	if (!Texture->AssetImportData)
	{
		Texture->AssetImportData = NewObject<UAssetImportData>(Texture, TEXT("AssetImportData"));
	}
	Texture->AssetImportData->Update(File);
	Texture->PostEditChange();
	Texture->MarkPackageDirty();
	if (bCreated)
	{
		FAssetRegistryModule::AssetCreated(Texture);
	}
	OutCreated.AddUnique(Texture->GetPathName());
	return Texture;
}

/**
 * MF_LilaFlipbookMotion: plays a Lila plume sheet with motion vector blending. Each frame is pushed along its own motion
 * before the crossfade, so smoke flows between frames instead of ghosting.
 */
void BuildMotionFunction(UMaterialFunction* Function, UTexture* Black, UTexture* Grey)
{
	FFunctionGraph G(Function, TEXT("Lila Flipbook Motion: plays a flipbook sheet from Lila (frames left to right, then top to bottom) with motion vector "
									"blending. Set Columns, Rows, Frames and MotionScale to what the export reported."));
	const TCHAR* Sheets = TEXT("Sheets");
	const TCHAR* Play = TEXT("Flipbook");
	UMaterialExpression* ColorTex = G.TextureInput(TEXT("ColorSheet"), Black, SAMPLERTYPE_Color, Sheets, TEXT("Lit colour, straight alpha."));
	UMaterialExpression* EmissiveTex = G.TextureInput(TEXT("EmissiveSheet"), Black, SAMPLERTYPE_Color, Sheets, TEXT("Fire colour."));
	UMaterialExpression* NormalTex = G.TextureInput(TEXT("NormalSheet"), Grey, SAMPLERTYPE_LinearColor, Sheets, TEXT("View normals, 0.5 flat."));
	UMaterialExpression* MotionTex = G.TextureInput(TEXT("MotionSheet"), Grey, SAMPLERTYPE_LinearColor, Sheets, TEXT("Motion to the next frame, 0.5 still."));
	UMaterialExpression* Columns = G.ScalarInput(TEXT("Columns"), 8.0f, Play, TEXT("Frames per row of the sheet."));
	UMaterialExpression* Rows = G.ScalarInput(TEXT("Rows"), 8.0f, Play, TEXT("Rows of the sheet."));
	UMaterialExpression* Frames = G.ScalarInput(TEXT("Frames"), 0.0f, Play, TEXT("Frames that play; 0 plays every cell."));
	UMaterialExpression* Fps = G.ScalarInput(TEXT("FPS"), 30.0f, Play, TEXT("Frames per second, when Phase is below 0."));
	UMaterialExpression* Phase = G.ScalarInput(TEXT("Phase"), -1.0f, Play, TEXT("0 to 1 plays the sheet once. Below 0 loops over time at FPS."));
	UMaterialExpression* Motion = G.ScalarInput(TEXT("MotionScale"), 0.0f, Play, TEXT("The motion sheet's scale, in cells; 0 crossfades without motion."));
	UMaterialExpression* Glow = G.ScalarInput(TEXT("EmissiveIntensity"), 1.0f, Play, TEXT("Multiplies the emissive sheet."));
	auto* UV0 = G.New<UMaterialExpressionTextureCoordinate>(-1600);
	UMaterialExpression* Uvs = G.Input(TEXT("UVs"), FunctionInput_Vector2, UV0, TEXT("UVs of one frame, 0 to 1; UV channel 0 when unconnected."));
	UMaterialExpression* Clock = G.Make(UMaterialExpressionTime::StaticClass(), -1600);
	UMaterialExpression* Time = G.Input(TEXT("Time"), FunctionInput_Scalar, Clock, TEXT("Seconds. The game's time when unconnected."));

	const TCHAR* Code = TEXT(R"(
float fbCount = max(Frames > 0.5 ? Frames : Columns * Rows, 1.0);
bool fbOnce = Phase >= 0.0;
float fbPos = fbOnce ? saturate(Phase) * (fbCount - 1.0) : Time * Fps;
float fbA = floor(fbPos);
float fbT = fbPos - fbA;
float fbB = fbA + 1.0;
if (fbOnce)
{
    fbB = min(fbB, fbCount - 1.0);
}
else
{
    fbA = fmod(fmod(fbA, fbCount) + fbCount, fbCount);
    fbB = fmod(fmod(fbB, fbCount) + fbCount, fbCount);
}
float2 fbCell = 1.0 / max(float2(Columns, Rows), 1.0);
float2 fbUv = saturate(UV);
float2 fbDx = ddx(UV) * fbCell;
float2 fbDy = ddy(UV) * fbCell;
float2 fbOrgA = float2(fmod(fbA, Columns), floor(fbA / Columns));
float2 fbOrgB = float2(fmod(fbB, Columns), floor(fbB / Columns));
float2 fbMvA = (Texture2DSampleGrad(MotionTex, MotionTexSampler, (fbOrgA + fbUv) * fbCell, fbDx, fbDy).rg * 2.0 - 1.0) * Motion;
float2 fbMvB = (Texture2DSampleGrad(MotionTex, MotionTexSampler, (fbOrgB + fbUv) * fbCell, fbDx, fbDy).rg * 2.0 - 1.0) * Motion;
float2 fbUvA = (fbOrgA + saturate(fbUv - fbMvA * fbT)) * fbCell;
float2 fbUvB = (fbOrgB + saturate(fbUv + fbMvB * (1.0 - fbT))) * fbCell;
EmissiveOut = lerp(Texture2DSampleGrad(EmissiveTex, EmissiveTexSampler, fbUvA, fbDx, fbDy).rgb,
    Texture2DSampleGrad(EmissiveTex, EmissiveTexSampler, fbUvB, fbDx, fbDy).rgb, fbT) * Glow;
float3 fbN = lerp(Texture2DSampleGrad(NormalTex, NormalTexSampler, fbUvA, fbDx, fbDy).rgb,
    Texture2DSampleGrad(NormalTex, NormalTexSampler, fbUvB, fbDx, fbDy).rgb, fbT) * 2.0 - 1.0;
NormalOut = dot(fbN, fbN) > 1e-3 ? normalize(fbN) : float3(0.0, 0.0, 1.0);
return lerp(Texture2DSampleGrad(ColorTex, ColorTexSampler, fbUvA, fbDx, fbDy),
    Texture2DSampleGrad(ColorTex, ColorTexSampler, fbUvB, fbDx, fbDy), fbT);
)");
	UMaterialExpressionCustom* Blend = CustomNode(G, CMOT_Float4, Code,
		{{TEXT("ColorTex"), ColorTex}, {TEXT("EmissiveTex"), EmissiveTex}, {TEXT("NormalTex"), NormalTex}, {TEXT("MotionTex"), MotionTex}, {TEXT("UV"), Uvs},
			{TEXT("Time"), Time}, {TEXT("Phase"), Phase}, {TEXT("Columns"), Columns}, {TEXT("Rows"), Rows}, {TEXT("Frames"), Frames}, {TEXT("Fps"), Fps},
			{TEXT("Motion"), Motion}, {TEXT("Glow"), Glow}},
		-600, {ExtraOutput(TEXT("EmissiveOut"), CMOT_Float3), ExtraOutput(TEXT("NormalOut"), CMOT_Float3)});
	Blend->Description = FString::Printf(TEXT("%s%d"), MotionTag, MotionVersion);
	auto* Rgb = G.New<UMaterialExpressionComponentMask>(-150);
	Rgb->R = Rgb->G = Rgb->B = true;
	Rgb->A = false;
	Rgb->Input.Connect(0, Blend);
	auto* Alpha = G.New<UMaterialExpressionComponentMask>(-150);
	Alpha->R = Alpha->G = Alpha->B = false;
	Alpha->A = true;
	Alpha->Input.Connect(0, Blend);
	G.Output(Rgb, TEXT("Color"), TEXT("The frame's colour."));
	G.Output(Alpha, TEXT("Alpha"), TEXT("The frame's coverage: to Opacity."));
	G.Output(Blend, TEXT("Emissive"), TEXT("The frame's fire."), 1);
	G.Output(Blend, TEXT("Normal"), TEXT("The frame's normal."), 2);
	G.Finish();
}

/** M_LilaPlumeFlipbook: lit translucent sprites; particle relative time plays the sheet once over the particle's life. */
void BuildFlipbookMaterial(UMaterial* Material, UMaterialFunction* Function, TArray<FString>& OutWarnings)
{
	Material->MaterialDomain = MD_Surface;
	// Premultiplied: a flame with no smoke around it has no opacity and must still add its light.
	Material->BlendMode = BLEND_AlphaComposite;
	Material->SetShadingModel(MSM_DefaultLit);
	Material->TranslucencyLightingMode = TLM_VolumetricDirectional;
	Material->SetUsageByFlag(MATUSAGE_NiagaraSprites, true);
	UMaterialExpressionMaterialFunctionCall* Call = ResetToFunctionCall(Material, Function);
	auto Make = [Material](UClass* Class, int32 X, int32 Y) { return UMaterialEditingLibrary::CreateMaterialExpression(Material, Class, X, Y); };
	bool bWired = ConnectFunctionOutputs(Call, {{TEXT("Normal"), MP_Normal}});
	auto Connect = [&bWired](UMaterialExpression* From, const TCHAR* Output, UMaterialExpression* To, const TCHAR* Input) {
		bWired &= UMaterialEditingLibrary::ConnectMaterialExpressions(From, Output, To, Input);
	};
	Connect(Make(UMaterialExpressionParticleRelativeTime::StaticClass(), -900, 0), TEXT(""), Call, TEXT("Phase"));
	UMaterialExpression* Particle = Make(UMaterialExpressionParticleColor::StaticClass(), -300, 200);
	auto* Tint = Cast<UMaterialExpressionCustom>(Make(UMaterialExpressionCustom::StaticClass(), 0, 0));
	Tint->Code = TEXT("OpacityOut = A * PA * F;\nGlowOut = E * PC * PA * F;\nreturn C * PC * OpacityOut;");
	Tint->OutputType = CMOT_Float3;
	Tint->Inputs.Reset();
	for (const TCHAR* Input : {TEXT("C"), TEXT("A"), TEXT("PC"), TEXT("PA"), TEXT("E"), TEXT("F")})
	{
		Tint->Inputs.AddDefaulted_GetRef().InputName = Input;
	}
	Tint->AdditionalOutputs = {ExtraOutput(TEXT("OpacityOut"), CMOT_Float1), ExtraOutput(TEXT("GlowOut"), CMOT_Float3)};
	Tint->RebuildOutputs();
	Connect(Call, TEXT("Color"), Tint, TEXT("C"));
	Connect(Call, TEXT("Alpha"), Tint, TEXT("A"));
	Connect(Call, TEXT("Emissive"), Tint, TEXT("E"));
	Connect(Particle, TEXT("RGB"), Tint, TEXT("PC"));
	Connect(Particle, TEXT("A"), Tint, TEXT("PA"));
	auto* Fade = Cast<UMaterialExpressionDepthFade>(Make(UMaterialExpressionDepthFade::StaticClass(), -300, 400));
	auto* Distance = Cast<UMaterialExpressionScalarParameter>(Make(UMaterialExpressionScalarParameter::StaticClass(), -550, 450));
	Distance->ParameterName = TEXT("SoftDistance");
	Distance->DefaultValue = 50.0f;
	Fade->FadeDistance.Connect(0, Distance);
	Connect(Fade, TEXT(""), Tint, TEXT("F"));
	bWired &= UMaterialEditingLibrary::ConnectMaterialProperty(Tint, TEXT("return"), MP_BaseColor);
	bWired &= UMaterialEditingLibrary::ConnectMaterialProperty(Tint, TEXT("OpacityOut"), MP_Opacity);
	bWired &= UMaterialEditingLibrary::ConnectMaterialProperty(Tint, TEXT("GlowOut"), MP_EmissiveColor);
	if (!bWired)
	{
		OutWarnings.Add(TEXT("Could not wire all of M_LilaPlumeFlipbook"));
	}
	Material->PostEditChange();
	Material->MarkPackageDirty();
}

/** Sets a module's float or vector2 constant wherever the emitter's scripts keep it. False when none of them has it. */
bool SetModuleConstant(UNiagaraSystem* System, FVersionedNiagaraEmitterData* Data, const FString& Suffix, const FVector2f& Value)
{
	bool bSet = false;
	TArray<UNiagaraScript*> Scripts;
	Data->GetScripts(Scripts, false);
	Scripts.Add(System->GetSystemSpawnScript());
	Scripts.Add(System->GetSystemUpdateScript());
	for (UNiagaraScript* Script : Scripts)
	{
		TArray<FNiagaraVariable> Variables;
		Script->RapidIterationParameters.GetParameters(Variables);
		for (const FNiagaraVariable& V : Variables)
		{
			if (!V.GetName().ToString().EndsWith(Suffix, ESearchCase::IgnoreCase))
			{
				continue;
			}
			if (V.GetType() == FNiagaraTypeDefinition::GetFloatDef())
			{
				bSet |= Script->RapidIterationParameters.SetParameterValue(Value.X, V);
			}
			else if (V.GetType() == FNiagaraTypeDefinition::GetVec2Def())
			{
				bSet |= Script->RapidIterationParameters.SetParameterValue(Value, V);
			}
		}
	}
	return bSet;
}

/** NS_<name>: one looping sprite as wide as the effect, living as long as the sheet plays. Left alone when it exists. */
UNiagaraSystem* FlipbookSystem(const FString& Folder, const FString& Name, UMaterialInterface* Material, double Width, double Seconds,
	TArray<FString>& Created, TArray<FString>& Warnings)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(LilaLinkPlume::FlipbookSystem);

	const FString AssetName = TEXT("NS_") + Name;
	if (UNiagaraSystem* Existing = AssetAt<UNiagaraSystem>(Folder, AssetName))
	{
		return Existing;
	}
	UNiagaraEmitter* Template = LoadObject<UNiagaraEmitter>(nullptr, TEXT("/Niagara/DefaultAssets/Templates/Emitters/SingleLoopingParticle.SingleLoopingParticle"));
	if (!Template)
	{
		Warnings.Add(TEXT("Niagara's SingleLoopingParticle template is missing, so no system was made"));
		return nullptr;
	}
	UPackage* Package = CreatePackage(*(Folder / AssetName));
	UNiagaraSystem* System = NewObject<UNiagaraSystem>(Package, *AssetName, RF_Public | RF_Standalone | RF_Transactional);
	UNiagaraSystemFactoryNew::InitializeSystem(System, true);
	FNiagaraEditorUtilities::AddEmitterToSystem(*System, *Template, Template->GetExposedVersion().VersionGuid);
	FVersionedNiagaraEmitterData* Data = System->GetNumEmitters() > 0 ? System->GetEmitterHandle(0).GetEmitterData() : nullptr;
	if (!Data)
	{
		Warnings.Add(TEXT("Niagara added no emitter to ") + AssetName);
		return nullptr;
	}
	bool bSprite = false;
	for (UNiagaraRendererProperties* Renderer : Data->GetRenderers())
	{
		if (UNiagaraSpriteRendererProperties* Sprite = Cast<UNiagaraSpriteRendererProperties>(Renderer))
		{
			Sprite->Material = Material;
			bSprite = true;
		}
	}
	if (!bSprite)
	{
		Warnings.Add(TEXT("The template emitter has no sprite renderer"));
	}
	// Both ends of the template's random lifetime, and no pause before it loops.
	const FVector2f Life = FVector2f(float(Seconds));
	const bool bLife = SetModuleConstant(System, Data, TEXT("InitializeParticle.Lifetime Min"), Life)
		&& SetModuleConstant(System, Data, TEXT("InitializeParticle.Lifetime Max"), Life);
	SetModuleConstant(System, Data, TEXT("EmitterState.Loop Delay"), FVector2f::ZeroVector);
	if (!bLife)
	{
		Warnings.Add(TEXT("Set the particle lifetime yourself: ") + FString::SanitizeFloat(Seconds) + TEXT(" s"));
	}
	const FVector2f Size = FVector2f(float(Width));
	if (!SetModuleConstant(System, Data, TEXT("InitializeParticle.Uniform Sprite Size"), Size)
		&& !SetModuleConstant(System, Data, TEXT("InitializeParticle.Sprite Size"), Size))
	{
		Warnings.Add(TEXT("Set the sprite size yourself: ") + FString::SanitizeFloat(Width) + TEXT(" cm"));
	}
	SetModuleConstant(System, Data, TEXT("EmitterState.Loop Duration"), FVector2f(float(Seconds)));
	System->RequestCompile(true);
	System->WaitForCompilationComplete();
	FAssetRegistryModule::AssetCreated(System);
	System->MarkPackageDirty();
	Created.AddUnique(System->GetPathName());
	return System;
}

TSharedPtr<FJsonValue> PlumeFlipbook(const TSharedPtr<FJsonObject>& Params, FString& OutError)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(LilaLinkPlume::PlumeFlipbook);

	const TSharedPtr<FJsonObject>* Textures = nullptr;
	FString Name, Folder;
	if (!Params->TryGetObjectField(TEXT("textures"), Textures) || !Params->TryGetStringField(TEXT("name"), Name))
	{
		OutError = TEXT("plumeFlipbook: give textures and name");
		return nullptr;
	}
	if (!Params->TryGetStringField(TEXT("folder"), Folder) || Folder.IsEmpty())
	{
		Folder = DefaultFolder;
	}
	struct FSheet
	{
		const TCHAR* Key;
		const TCHAR* Parameter;
		const TCHAR* Suffix;
		bool bSrgb;
	};
	const FSheet Sheets[] = {{TEXT("color"), TEXT("ColorSheet"), TEXT("_Color"), true}, {TEXT("emissive"), TEXT("EmissiveSheet"), TEXT("_Emissive"), true},
		{TEXT("normal"), TEXT("NormalSheet"), TEXT("_Normal"), false}, {TEXT("motion"), TEXT("MotionSheet"), TEXT("_Motion"), false}};
	TArray<FString> Created, Warnings;
	TMap<FString, UTexture*> Imported;
	for (const FSheet& S : Sheets)
	{
		FString File;
		if (!(*Textures)->TryGetStringField(S.Key, File) || File.IsEmpty())
		{
			continue;
		}
		UTexture2D* Texture = ImportSheet(File, Folder, TEXT("T_") + Name + S.Suffix, S.bSrgb, Created, OutError);
		if (!Texture)
		{
			return nullptr;
		}
		Imported.Add(S.Key, Texture);
	}
	if (Imported.IsEmpty())
	{
		OutError = TEXT("plumeFlipbook: textures names no sheet (color, emissive, normal, motion)");
		return nullptr;
	}
	FString Error;
	const FMaterialPair Pair = FindOrCreateMaterialPair(MastersFolderPath(), TEXT("MF_LilaFlipbookMotion"), TEXT("M_LilaPlumeFlipbook"), Error);
	if (!Pair.Material)
	{
		OutError = TEXT("plumeFlipbook: ") + Error;
		return nullptr;
	}
	UTexture2D* Black = SmallTexture(TEXT("T_LilaPlumeBlack"), 0, 0, true, Created);
	UTexture2D* Grey = SmallTexture(TEXT("T_LilaPlumeNeutral"), 128, 255, false, Created);
	if (Pair.bCreated || VersionOf(Pair.Function, MotionTag) < MotionVersion)
	{
		BuildMotionFunction(Pair.Function, Black, Grey);
		BuildFlipbookMaterial(Pair.Material, Pair.Function, Warnings);
		Created.AddUnique(Pair.Function->GetPathName());
		Created.AddUnique(Pair.Material->GetPathName());
	}
	UMaterialInstanceConstant* Instance = InstanceOf(Pair.Material, Folder, TEXT("MI_") + Name);
	if (!Instance)
	{
		OutError = TEXT("plumeFlipbook: could not create MI_") + Name;
		return nullptr;
	}
	TSharedRef<FJsonObject> Paths = MakeShared<FJsonObject>();
	for (const FSheet& S : Sheets)
	{
		UTexture* const* Texture = Imported.Find(S.Key);
		UTexture* Value = Texture ? *Texture : S.bSrgb ? Black : Grey;
		Instance->SetTextureParameterValueEditorOnly(FMaterialParameterInfo(S.Parameter), Value);
		if (Texture)
		{
			Paths->SetStringField(S.Key, Value->GetPathName());
		}
	}
	const double Columns = Num(Params, TEXT("columns"), 1.0);
	const double Rows = Num(Params, TEXT("rows"), 1.0);
	auto Scalar = [&](const TCHAR* Parameter, double Value) { Instance->SetScalarParameterValueEditorOnly(FMaterialParameterInfo(Parameter), float(Value)); };
	Scalar(TEXT("Columns"), Columns);
	Scalar(TEXT("Rows"), Rows);
	Scalar(TEXT("Frames"), Num(Params, TEXT("frames"), Columns * Rows));
	Scalar(TEXT("FPS"), Num(Params, TEXT("frameRate"), 30.0));
	Scalar(TEXT("MotionScale"), Imported.Contains(TEXT("motion")) ? Num(Params, TEXT("motionScale"), 0.0) : 0.0);
	Scalar(TEXT("EmissiveIntensity"), Num(Params, TEXT("emissiveScale"), 1.0));
	Instance->PostEditChange();
	Instance->MarkPackageDirty();
	Created.AddUnique(Instance->GetPathName());
	const double Frames = Num(Params, TEXT("frames"), Columns * Rows);
	const UNiagaraSystem* System = FlipbookSystem(Folder, Name, Instance, Num(Params, TEXT("worldWidth"), 100.0),
		FMath::Max(Frames / FMath::Max(Num(Params, TEXT("frameRate"), 30.0), 1.0), 0.01), Created, Warnings);

	TArray<FString> SaveErrors;
	SaveAssetPaths(Created, SaveErrors);
	Warnings.Append(SaveErrors);
	for (const FString& W : Warnings)
	{
		UE_LOG(LogLilaLink, Warning, TEXT("plumeFlipbook: %s"), *W);
	}
	TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
	Out->SetStringField(TEXT("material"), Instance->GetPathName());
	Out->SetStringField(TEXT("function"), Pair.Function->GetPathName());
	if (System)
	{
		Out->SetStringField(TEXT("system"), System->GetPathName());
	}
	Out->SetObjectField(TEXT("textures"), Paths);
	Out->SetField(TEXT("warnings"), Strings(Warnings));
	return MakeShared<FJsonValueObject>(Out);
}
} // namespace

void AddPlumeMethods(TMap<FString, FLilaLinkMethod>& Methods)
{
	Methods.Add(TEXT("placePlume"), LilaLink::Sync(&PlacePlume));
	Methods.Add(TEXT("plumeFlipbook"), LilaLink::Sync(&PlumeFlipbook));
}
} // namespace LilaLink

#undef LOCTEXT_NAMESPACE
