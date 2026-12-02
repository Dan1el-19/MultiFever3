@{
    Severity     = @('Error', 'Warning')
    ExcludeRules = @(
        # Narzędzie CLI dla człowieka: wyjście idzie na konsolę.
        'PSAvoidUsingWriteHost',
        # Własny przełącznik -DryRun zamiast -WhatIf/-Confirm.
        'PSUseShouldProcessForStateChangingFunctions'
    )
}
